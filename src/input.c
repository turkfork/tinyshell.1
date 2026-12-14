/*
 * input.c — history and the interactive line editor:
 * syntax highlighting, history autosuggestions, Ctrl+R search,
 * prefix history search, tab completion, emacs-style keys,
 * multi-line input, bracketed paste and Ctrl+X Ctrl+E.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <termios.h>
#include <errno.h>
#include <poll.h>
#include <wchar.h>
#include <limits.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "../include/input.h"
#include "../include/color.h"
#include "../include/complete.h"
#include "../include/prompt.h"
#include "../include/shell.h"
#include "../include/util.h"

int input_cancelled = 0;

/* ================================================================== */
/* history                                                            */
/* ================================================================== */

static char **hist = NULL;
static int hist_n = 0, hist_cap = 0;

static int hist_max(void)
{
    const char *s = getenv("TSH_HISTSIZE");
    int n = s ? atoi(s) : 0;
    return n > 0 ? n : 10000;
}

static char *hist_path(void)
{
    const char *f = getenv("TSH_HISTFILE");
    if (f && *f)
        return xstrdup(f);
    sbuf_t b;
    sb_init(&b);
    sb_printf(&b, "%s/.tinyshell_history", home_dir());
    return sb_steal(&b);
}

static void hist_push_raw(const char *line)
{
    if (hist_n == hist_cap)
    {
        hist_cap = hist_cap ? hist_cap * 2 : 256;
        hist = xrealloc(hist, (size_t)hist_cap * sizeof(char *));
    }
    hist[hist_n++] = xstrdup(line);
    int max = hist_max();
    if (hist_n > max)
    {
        int drop = hist_n - max;
        for (int i = 0; i < drop; i++)
            free(hist[i]);
        memmove(hist, hist + drop, (size_t)(hist_n - drop) * sizeof(char *));
        hist_n -= drop;
    }
}

/* Multi-line entries are stored with a trailing backslash on each inner line. */
static void write_entry(FILE *f, const char *e)
{
    for (; *e; e++)
    {
        if (*e == '\n')
            fputs("\\\n", f);
        else
            fputc(*e, f);
    }
    fputc('\n', f);
}

void history_init(void)
{
    char *path = hist_path();
    FILE *f = fopen(path, "r");
    if (!f)
    {
        free(path);
        return;
    }

    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    sbuf_t acc;
    sb_init(&acc);
    int entries = 0;

    while ((n = getline(&line, &cap, f)) > 0)
    {
        if (line[n - 1] == '\n')
            line[--n] = '\0';
        int bs = 0;
        while (bs < n && line[n - 1 - bs] == '\\')
            bs++;
        if (bs % 2 == 1)
        {
            sb_putn(&acc, line, (size_t)n - 1);
            sb_putc(&acc, '\n');
            continue;
        }
        sb_puts(&acc, line);
        if (acc.len)
        {
            hist_push_raw(acc.s);
            entries++;
        }
        sb_clear(&acc);
    }
    if (acc.len)
    {
        hist_push_raw(acc.s);
        entries++;
    }
    free(line);
    sb_free(&acc);
    fclose(f);

    /* the file only ever grows; trim it once it gets well past the limit */
    if (entries > hist_max() + hist_max() / 4)
    {
        f = fopen(path, "w");
        if (f)
        {
            for (int i = 0; i < hist_n; i++)
                write_entry(f, hist[i]);
            fclose(f);
        }
    }
    free(path);
}

void history_add(const char *line)
{
    if (!line[0])
        return;
    if (OPT(OPT_HISTIGNORESPACE) && (line[0] == ' ' || line[0] == '\t'))
        return;
    if (hist_n > 0 && strcmp(hist[hist_n - 1], line) == 0)
        return;

    if (OPT(OPT_HISTDEDUP))
    {
        int j = 0;
        for (int i = 0; i < hist_n; i++)
        {
            if (strcmp(hist[i], line) == 0)
                free(hist[i]);
            else
                hist[j++] = hist[i];
        }
        hist_n = j;
    }

    hist_push_raw(line);

    char *path = hist_path();
    FILE *f = fopen(path, "a");
    if (f)
    {
        write_entry(f, line);
        fclose(f);
    }
    free(path);
}

int history_len(void) { return hist_n; }
const char *history_at(int i) { return (i >= 0 && i < hist_n) ? hist[i] : ""; }

void history_clear(void)
{
    for (int i = 0; i < hist_n; i++)
        free(hist[i]);
    hist_n = 0;
    char *path = hist_path();
    FILE *f = fopen(path, "w");
    if (f)
        fclose(f);
    free(path);
}

static const char *last_word(const char *s, size_t *len)
{
    const char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        e--;
    const char *b = e;
    while (b > s && !isspace((unsigned char)b[-1]))
        b--;
    *len = (size_t)(e - b);
    return b;
}

char *history_expand(const char *line, int *changed)
{
    sbuf_t o;
    sb_init(&o);
    sb_puts(&o, "");
    *changed = 0;
    int sq = 0;

    for (const char *p = line; *p;)
    {
        if (*p == '\'')
        {
            sq = !sq;
            sb_putc(&o, *p++);
            continue;
        }
        if (*p == '\\' && p[1])
        {
            sb_putn(&o, p, 2);
            p += 2;
            continue;
        }
        if (sq || *p != '!' || !p[1] || strchr(" \t\n=(\"", p[1]) || (p > line && p[-1] == '$'))
        {
            sb_putc(&o, *p++);
            continue;
        }

        const char *last = hist_n ? hist[hist_n - 1] : NULL;
        const char *q = p + 1;
        sbuf_t ev;
        sb_init(&ev);
        int found = 0;

        if (*q == '!')
        {
            q++;
            if (last) { sb_puts(&ev, last); found = 1; }
        }
        else if (*q == '$')
        {
            q++;
            if (last)
            {
                size_t n;
                const char *w = last_word(last, &n);
                sb_putn(&ev, w, n);
                found = 1;
            }
        }
        else if (*q == '*')
        {
            q++;
            if (last)
            {
                const char *s = last;
                while (*s && !isspace((unsigned char)*s)) s++;
                while (isspace((unsigned char)*s)) s++;
                sb_puts(&ev, s);
                found = 1;
            }
        }
        else if (isdigit((unsigned char)*q) || (*q == '-' && isdigit((unsigned char)q[1])))
        {
            int neg = *q == '-';
            if (neg) q++;
            int n = 0;
            while (isdigit((unsigned char)*q))
                n = n * 10 + (*q++ - '0');
            int idx = neg ? hist_n - n : n - 1;
            if (idx >= 0 && idx < hist_n)
            {
                sb_puts(&ev, hist[idx]);
                found = 1;
            }
        }
        else
        {
            const char *s = q;
            while (*q && !isspace((unsigned char)*q) && !strchr(";&|", *q))
                q++;
            size_t pl = (size_t)(q - s);
            for (int i = hist_n - 1; i >= 0; i--)
                if (strncmp(hist[i], s, pl) == 0)
                {
                    sb_puts(&ev, hist[i]);
                    found = 1;
                    break;
                }
        }

        if (!found)
        {
            fprintf(stderr, "tinyshell: %.*s: event not found\n", (int)(q - p), p);
            sb_free(&ev);
            sb_free(&o);
            return NULL;
        }
        sb_puts(&o, ev.s ? ev.s : "");
        sb_free(&ev);
        *changed = 1;
        p = q;
    }
    return sb_steal(&o);
}

/* ================================================================== */
/* terminal                                                           */
/* ================================================================== */

static struct termios orig_termios;
static int raw_on = 0;

static void raw_enable(void)
{
    if (raw_on || !isatty(STDIN_FILENO))
        return;
    if (tcgetattr(STDIN_FILENO, &orig_termios) < 0)
        return;
    struct termios raw = orig_termios;
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ISIG | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSADRAIN, &raw);
    write_all(STDOUT_FILENO, "\033[?2004h", 8);   /* bracketed paste on */
    raw_on = 1;
}

static void raw_disable(void)
{
    if (!raw_on)
        return;
    write_all(STDOUT_FILENO, "\033[?2004l", 8);
    tcsetattr(STDIN_FILENO, TCSADRAIN, &orig_termios);
    raw_on = 0;
}

static int term_cols(void)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
        return ws.ws_col;
    return 80;
}

/* Display width of text, skipping escape sequences; newline/tab count as 1. */
static int text_width(const char *s, size_t n)
{
    int w = 0;
    size_t i = 0;
    mbstate_t st;
    memset(&st, 0, sizeof(st));
    while (i < n)
    {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x1b)
        {
            i++;
            if (i < n && s[i] == '[')
            {
                i++;
                while (i < n && !((unsigned char)s[i] >= 0x40 && (unsigned char)s[i] <= 0x7e))
                    i++;
                i++;
            }
            else if (i < n && s[i] == ']')
            {
                while (i < n && s[i] != '\a' && s[i] != 0x1b)
                    i++;
                i += (i < n && s[i] == 0x1b) ? 2 : 1;
            }
            else
                i++;
            continue;
        }
        if (c < 0x80)
        {
            w += (c >= 32 || c == '\n' || c == '\t');
            i++;
            continue;
        }
        wchar_t wc;
        size_t r = mbrtowc(&wc, s + i, n - i, &st);
        if (r == (size_t)-1 || r == (size_t)-2 || r == 0)
        {
            memset(&st, 0, sizeof(st));
            i++;
            w++;
            continue;
        }
        int cw = wcwidth(wc);
        w += cw < 0 ? 1 : cw;
        i += r;
    }
    return w;
}

#define K_NONE       1000
#define K_UP         1001
#define K_DOWN       1002
#define K_LEFT       1003
#define K_RIGHT      1004
#define K_HOME       1005
#define K_END        1006
#define K_DEL        1007
#define K_WLEFT      1008
#define K_WRIGHT     1009
#define K_WDEL_FWD   1010
#define K_WDEL_BACK  1011
#define K_LASTARG    1012
#define K_ALT_ENTER  1013
#define K_PASTE      1014
#define K_RESIZE     1015
#define K_EOF        1016

static int read_byte(void)
{
    unsigned char c;
    for (;;)
    {
        ssize_t r = read(STDIN_FILENO, &c, 1);
        if (r == 1)
            return c;
        if (r < 0 && errno == EINTR)
        {
            if (sh_got_sigwinch)
                return -2;
            continue;
        }
        return -1;
    }
}

static int read_byte_timeout(int ms)
{
    struct pollfd pf = {STDIN_FILENO, POLLIN, 0};
    if (poll(&pf, 1, ms) <= 0)
        return -1;
    int c = read_byte();
    return c < 0 ? -1 : c;
}

static int read_key(void)
{
    int c = read_byte();
    if (c == -1)
        return K_EOF;
    if (c == -2)
        return K_RESIZE;
    if (c != 27)
        return c;

    int c1 = read_byte_timeout(50);
    if (c1 < 0)
        return K_NONE;

    if (c1 == '[')
    {
        char params[16];
        int np = 0, f;
        for (;;)
        {
            f = read_byte_timeout(50);
            if (f < 0)
                return K_NONE;
            if ((f >= '0' && f <= '9') || f == ';')
            {
                if (np < 15)
                    params[np++] = (char)f;
                continue;
            }
            break;
        }
        params[np] = '\0';
        char *semi = strchr(params, ';');
        int mod = semi ? atoi(semi + 1) : 0;
        int num = atoi(params);
        int word = (mod == 3 || mod == 5 || mod == 9);

        switch (f)
        {
            case 'A': return K_UP;
            case 'B': return K_DOWN;
            case 'C': return word ? K_WRIGHT : K_RIGHT;
            case 'D': return word ? K_WLEFT : K_LEFT;
            case 'H': return K_HOME;
            case 'F': return K_END;
            case '~':
                switch (num)
                {
                    case 1: case 7: return K_HOME;
                    case 4: case 8: return K_END;
                    case 3: return K_DEL;
                    case 200: return K_PASTE;
                }
        }
        return K_NONE;
    }

    if (c1 == 'O')
    {
        switch (read_byte_timeout(50))
        {
            case 'A': return K_UP;
            case 'B': return K_DOWN;
            case 'C': return K_RIGHT;
            case 'D': return K_LEFT;
            case 'H': return K_HOME;
            case 'F': return K_END;
        }
        return K_NONE;
    }

    switch (c1)
    {
        case 'b': case 'B': return K_WLEFT;
        case 'f': case 'F': return K_WRIGHT;
        case 'd': case 'D': return K_WDEL_FWD;
        case 127: case 8:   return K_WDEL_BACK;
        case '.': case '_': return K_LASTARG;
        case '\r': case '\n': return K_ALT_ENTER;
    }
    return K_NONE;
}

/* ================================================================== */
/* editor state                                                       */
/* ================================================================== */

typedef struct {
    sbuf_t b;
    size_t pos;
    const char *head;     /* prompt lines above the input line (printed once) */
    size_t headlen;
    const char *plast;    /* last line of the prompt */
    int pw;               /* its width */
    int crow;             /* cursor row at last refresh, relative to the first row */
    int hidx;             /* history navigation index (hist_n = not navigating) */
    char *hsaved;         /* what was typed before navigating */
    int nosugg;
} ed_t;

static char *killbuf = NULL;

static size_t ed_prev(ed_t *e, size_t p)
{
    if (!p)
        return 0;
    p--;
    while (p > 0 && ((unsigned char)e->b.s[p] & 0xC0) == 0x80)
        p--;
    return p;
}

static size_t ed_next(ed_t *e, size_t p)
{
    if (p >= e->b.len)
        return e->b.len;
    p++;
    while (p < e->b.len && ((unsigned char)e->b.s[p] & 0xC0) == 0x80)
        p++;
    return p;
}

static void ed_touched(ed_t *e)
{
    e->hidx = hist_n;
    free(e->hsaved);
    e->hsaved = NULL;
}

static void ed_insert(ed_t *e, const char *s, size_t n)
{
    sb_reserve(&e->b, n);
    memmove(e->b.s + e->pos + n, e->b.s + e->pos, e->b.len - e->pos + 1);
    memcpy(e->b.s + e->pos, s, n);
    e->b.len += n;
    e->pos += n;
    ed_touched(e);
}

static void ed_delete(ed_t *e, size_t from, size_t to)
{
    if (to <= from)
        return;
    memmove(e->b.s + from, e->b.s + to, e->b.len - to + 1);
    e->b.len -= to - from;
    if (e->pos >= to)
        e->pos -= to - from;
    else if (e->pos > from)
        e->pos = from;
    ed_touched(e);
}

static void ed_kill(ed_t *e, size_t from, size_t to)
{
    if (to <= from)
        return;
    free(killbuf);
    killbuf = xstrndup(e->b.s + from, to - from);
    ed_delete(e, from, to);
}

static void ed_set(ed_t *e, const char *s)
{
    sb_clear(&e->b);
    sb_puts(&e->b, s);
    e->pos = e->b.len;
}

/* ================================================================== */
/* rendering                                                          */
/* ================================================================== */

static void emit(sbuf_t *o, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        if (s[i] == '\n')
            sb_puts(o, "\xe2\x86\xb5");   /* ↵ */
        else if (s[i] == '\t')
            sb_putc(o, ' ');
        else
            sb_putc(o, s[i]);
    }
}

static int is_op_char(char c)
{
    return c == '|' || c == '&' || c == ';';
}

static size_t word_end(const char *s, size_t i, size_t n)
{
    char q = 0;
    while (i < n)
    {
        char c = s[i];
        if (q)
        {
            if (c == q)
                q = 0;
            else if (c == '\\' && q == '"' && i + 1 < n)
                i++;
            i++;
            continue;
        }
        if (c == '\\' && i + 1 < n)
        {
            i += 2;
            continue;
        }
        if (c == '\'' || c == '"')
        {
            q = c;
            i++;
            continue;
        }
        if (c == '$' && i + 1 < n && s[i + 1] == '(')
        {
            int depth = 0;
            i += 2;
            while (i < n && !(s[i] == ')' && depth == 0))
            {
                if (s[i] == '(') depth++;
                else if (s[i] == ')') depth--;
                i++;
            }
            if (i < n)
                i++;
            continue;
        }
        if (isspace((unsigned char)c) || is_op_char(c) || c == '<' || c == '>')
            break;
        i++;
    }
    return i;
}

static void unquote_into(const char *s, size_t n, sbuf_t *out)
{
    char q = 0;
    for (size_t i = 0; i < n; i++)
    {
        char c = s[i];
        if (q)
        {
            if (c == q)
                q = 0;
            else
                sb_putc(out, c);
        }
        else if (c == '\'' || c == '"')
            q = c;
        else if (c == '\\' && i + 1 < n)
            sb_putc(out, s[++i]);
        else
            sb_putc(out, c);
    }
}

static int is_cmd_prefix(const char *w)
{
    static const char *pre[] = {"sudo", "doas", "time", "exec", "nohup", "builtin", "command",
                                "env", "xargs", "watch", "!", NULL};
    for (int i = 0; pre[i]; i++)
        if (!strcmp(w, pre[i]))
            return 1;
    return 0;
}

static void render_arg(sbuf_t *o, const char *s, size_t n, const char *c_str, const char *c_var, const char *rs)
{
    size_t i = 0;
    while (i < n)
    {
        char c = s[i];
        if (c == '\'' || c == '"')
        {
            size_t j = i + 1;
            while (j < n && s[j] != c)
            {
                if (c == '"' && s[j] == '\\' && j + 1 < n)
                    j++;
                j++;
            }
            if (j < n)
                j++;
            sb_puts(o, c_str);
            emit(o, s + i, j - i);
            sb_puts(o, rs);
            i = j;
            continue;
        }
        if (c == '\\' && i + 1 < n)
        {
            emit(o, s + i, 2);
            i += 2;
            continue;
        }
        if (c == '$' && i + 1 < n)
        {
            size_t j = i + 1;
            if (s[j] == '{')
            {
                while (j < n && s[j] != '}') j++;
                if (j < n) j++;
            }
            else if (s[j] == '(')
                j++;
            else if (strchr("?$!#@*", s[j]) || isdigit((unsigned char)s[j]))
                j++;
            else
                while (j < n && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
            sb_puts(o, c_var);
            emit(o, s + i, j - i);
            sb_puts(o, rs);
            i = j;
            continue;
        }
        emit(o, s + i, 1);
        i++;
    }
}

static void highlight(sbuf_t *o, const char *s, size_t n)
{
    char c_cmd[96], c_err[96], c_str[96], c_var[96], c_op[96], c_cmt[96];
    snprintf(c_cmd, sizeof(c_cmd), "%s", color_env("TSH_COLOR_CMD", "bold green"));
    snprintf(c_err, sizeof(c_err), "%s", color_env("TSH_COLOR_ERR", "bold red"));
    snprintf(c_str, sizeof(c_str), "%s", color_env("TSH_COLOR_STR", "yellow"));
    snprintf(c_var, sizeof(c_var), "%s", color_env("TSH_COLOR_VAR", "cyan"));
    snprintf(c_op, sizeof(c_op), "%s", color_env("TSH_COLOR_OP", "magenta"));
    snprintf(c_cmt, sizeof(c_cmt), "%s", color_env("TSH_COLOR_COMMENT", "dim"));
    const char *rs = C_RESET;

    int cmdpos = 1;
    size_t i = 0;
    while (i < n)
    {
        char c = s[i];
        if (isspace((unsigned char)c))
        {
            if (c == '\n')
                cmdpos = 1;
            emit(o, s + i, 1);
            i++;
            continue;
        }
        if (c == '#' && (i == 0 || isspace((unsigned char)s[i - 1])))
        {
            sb_puts(o, c_cmt);
            emit(o, s + i, n - i);
            sb_puts(o, rs);
            break;
        }
        if (is_op_char(c) && !(c == '&' && i + 1 < n && s[i + 1] == '>'))
        {
            size_t j = i;
            while (j < n && is_op_char(s[j]))
                j++;
            sb_puts(o, c_op);
            emit(o, s + i, j - i);
            sb_puts(o, rs);
            cmdpos = 1;
            i = j;
            continue;
        }
        if (c == '<' || c == '>' || (c == '&' && i + 1 < n && s[i + 1] == '>') ||
            (isdigit((unsigned char)c) && i + 1 < n && (s[i + 1] == '>' || s[i + 1] == '<')))
        {
            size_t j = i;
            while (j < n && isdigit((unsigned char)s[j])) j++;
            while (j < n && strchr("<>&|", s[j])) j++;
            while (j < n && (isdigit((unsigned char)s[j]) || s[j] == '-') && s[j - 1] == '&') j++;
            sb_puts(o, c_op);
            emit(o, s + i, j - i);
            sb_puts(o, rs);
            i = j;
            continue;
        }

        size_t j = word_end(s, i, n);
        if (j == i)
            j = i + 1;

        if (cmdpos)
        {
            const char *eq = memchr(s + i, '=', j - i);
            if (eq && is_valid_name(s + i, (size_t)(eq - (s + i))))
            {
                sb_puts(o, c_var);
                emit(o, s + i, (size_t)(eq - (s + i)));
                sb_puts(o, rs);
                render_arg(o, eq, (size_t)(s + j - eq), c_str, c_var, rs);
            }
            else
            {
                sbuf_t w;
                sb_init(&w);
                sb_puts(&w, "");
                unquote_into(s + i, j - i, &w);
                if (w.s[0] == '~')
                {
                    sbuf_t t;
                    sb_init(&t);
                    sb_puts(&t, home_dir());
                    sb_puts(&t, w.s + 1);
                    sb_free(&w);
                    w = t;
                }
                int ok = strchr(w.s, '$') || command_exists(w.s);
                sb_puts(o, ok ? c_cmd : c_err);
                emit(o, s + i, j - i);
                sb_puts(o, rs);
                cmdpos = is_cmd_prefix(w.s);
                sb_free(&w);
            }
        }
        else
            render_arg(o, s + i, j - i, c_str, c_var, rs);
        i = j;
    }
}

static const char *find_suggestion(ed_t *e)
{
    if (!OPT(OPT_AUTOSUGGEST) || e->nosugg || e->b.len == 0 || e->pos != e->b.len ||
        memchr(e->b.s, '\n', e->b.len))
        return NULL;
    for (int i = hist_n - 1; i >= 0; i--)
        if (strncmp(hist[i], e->b.s, e->b.len) == 0 && hist[i][e->b.len] &&
            !strchr(hist[i] + e->b.len, '\n'))
            return hist[i] + e->b.len;
    return NULL;
}

static void refresh(ed_t *e)
{
    sbuf_t o;
    sb_init(&o);
    int cols = term_cols();

    if (e->crow > 0)
        sb_printf(&o, "\033[%dA", e->crow);
    sb_puts(&o, "\r\033[J");
    sb_puts(&o, e->plast);

    if (OPT(OPT_HIGHLIGHT) && use_color())
        highlight(&o, e->b.s, e->b.len);
    else
        emit(&o, e->b.s, e->b.len);

    const char *sugg = find_suggestion(e);
    if (sugg)
    {
        sb_puts(&o, color_env("TSH_COLOR_SUGGEST", "dim"));
        emit(&o, sugg, strlen(sugg));
        sb_puts(&o, c_reset());
    }

    int w_before = e->pw + text_width(e->b.s, e->pos);
    int w_total = e->pw + text_width(e->b.s, e->b.len) + (sugg ? text_width(sugg, strlen(sugg)) : 0);
    int end_row = w_total / cols;
    if (w_total > 0 && w_total % cols == 0)
        sb_puts(&o, "\r\n");

    int cur_row = w_before / cols, cur_col = w_before % cols;
    if (end_row - cur_row > 0)
        sb_printf(&o, "\033[%dA", end_row - cur_row);
    sb_puts(&o, "\r");
    if (cur_col > 0)
        sb_printf(&o, "\033[%dC", cur_col);
    e->crow = cur_row;

    write_all(STDOUT_FILENO, o.s, o.len);
    sb_free(&o);
}

/* Put the cursor below the input (to print something), keeping the line visible. */
static void ed_below(ed_t *e)
{
    size_t save = e->pos;
    e->pos = e->b.len;
    e->nosugg = 1;
    refresh(e);
    write_all(STDOUT_FILENO, "\r\n", 2);
    e->pos = save;
    e->nosugg = 0;
}

static void ed_redraw_all(ed_t *e)
{
    write_all(STDOUT_FILENO, e->head, e->headlen);
    e->crow = 0;
    refresh(e);
}

/* ================================================================== */
/* history navigation and search                                      */
/* ================================================================== */

static void hist_move(ed_t *e, int dir)
{
    if (e->hidx >= hist_n && dir > 0)
        return;
    if (e->hidx >= hist_n)
    {
        free(e->hsaved);
        e->hsaved = xstrdup(e->b.s);
    }
    const char *prefix = e->hsaved ? e->hsaved : "";
    size_t pl = strlen(prefix);

    int i = e->hidx;
    for (;;)
    {
        i += dir;
        if (i < 0)
            return;
        if (i >= hist_n)
        {
            e->hidx = hist_n;
            ed_set(e, prefix);
            return;
        }
        if (strncmp(hist[i], prefix, pl) == 0 && strcmp(hist[i], e->b.s) != 0)
            break;
    }
    e->hidx = i;
    ed_set(e, hist[i]);
}

/* Returns 1 to run the found line, 0 to keep editing. */
static int reverse_search(ed_t *e)
{
    sbuf_t q;
    sb_init(&q);
    sb_puts(&q, "");
    char *orig = xstrdup(e->b.s);
    int match = -1;
    const char *saved_plast = e->plast;
    int saved_pw = e->pw;
    int result = 0;
    char pbuf[512];

    for (;;)
    {
        snprintf(pbuf, sizeof(pbuf), "%s(%ssearch%s)`%s': ", color_spec("dim"),
                 match < 0 && q.len ? "failed " : "", c_reset(), q.s);
        e->plast = pbuf;
        e->pw = text_width(pbuf, strlen(pbuf));
        e->nosugg = 1;
        if (match >= 0)
        {
            ed_set(e, hist[match]);
            const char *at = strstr(hist[match], q.s);
            e->pos = at ? (size_t)(at - hist[match]) : 0;
        }
        else if (!q.len)
            ed_set(e, orig);
        refresh(e);

        int k = read_key();
        if (k == K_RESIZE)
        {
            sh_got_sigwinch = 0;
            continue;
        }
        if (k == 18 || k == 19)   /* Ctrl+R: older, Ctrl+S: newer */
        {
            int step = k == 18 ? -1 : 1;
            int start = match >= 0 ? match + step : (step < 0 ? hist_n - 1 : 0);
            for (int i = start; i >= 0 && i < hist_n; i += step)
                if (q.len && strstr(hist[i], q.s))
                {
                    match = i;
                    break;
                }
            continue;
        }
        if (k == 127 || k == 8)
        {
            if (q.len)
            {
                size_t l = q.len - 1;
                while (l > 0 && ((unsigned char)q.s[l] & 0xC0) == 0x80)
                    l--;
                q.len = l;
                q.s[l] = '\0';
            }
            match = -1;
            for (int i = hist_n - 1; i >= 0 && q.len; i--)
                if (strstr(hist[i], q.s))
                {
                    match = i;
                    break;
                }
            continue;
        }
        if (k == 7 || k == 3 || k == K_EOF)   /* Ctrl+G / Ctrl+C: cancel */
        {
            ed_set(e, orig);
            break;
        }
        if (k == '\r' || k == '\n')
        {
            result = 1;
            break;
        }
        if (k >= 32 && k < 256 && k != 127)
        {
            char ch = (char)k;
            sb_putc(&q, ch);
            int start = match >= 0 ? match : hist_n - 1;
            int found = -1;
            for (int i = start; i >= 0; i--)
                if (strstr(hist[i], q.s))
                {
                    found = i;
                    break;
                }
            match = found;
            continue;
        }
        /* any other key: keep the match and go back to editing */
        e->pos = e->b.len;
        break;
    }

    e->plast = saved_plast;
    e->pw = saved_pw;
    e->nosugg = 0;
    ed_touched(e);
    sb_free(&q);
    free(orig);
    return result;
}

/* ================================================================== */
/* completion                                                         */
/* ================================================================== */

static const char *tsh_subs[] = {"version", "update", "theme", "colors", "config", "reload",
                                 "history", "image", "plugin", "help", NULL};

static int needs_escape(char c)
{
    return c && strchr(" \t\n'\"\\$&|;<>()*?[]!#{}`", c) != NULL;
}

static void build_replacement(sbuf_t *out, const char *cand, char qc, int is_var, int final)
{
    size_t n = strlen(cand);
    int is_dir = n && cand[n - 1] == '/';

    if (is_var)
    {
        sb_puts(out, cand);
        if (final)
            sb_putc(out, ' ');
        return;
    }
    if (qc)
    {
        sb_putc(out, qc);
        for (const char *p = cand; *p; p++)
        {
            if (qc == '"' && strchr("\"\\$`", *p))
                sb_putc(out, '\\');
            sb_putc(out, *p);
        }
        if (final && !is_dir)
        {
            sb_putc(out, qc);
            sb_putc(out, ' ');
        }
        return;
    }
    for (const char *p = cand; *p; p++)
    {
        if (needs_escape(*p))
            sb_putc(out, '\\');
        sb_putc(out, *p);
    }
    if (final && !is_dir)
        sb_putc(out, ' ');
}

static void show_list(ed_t *e, strvec_t *c, int kind)
{
    ed_below(e);

    if (c->n > 120)
    {
        char msg[96];
        int len = snprintf(msg, sizeof(msg), "Show all %d possibilities? (y/n) ", c->n);
        write_all(STDOUT_FILENO, msg, (size_t)len);
        int k = read_key();
        write_all(STDOUT_FILENO, "\r\n", 2);
        if (k != 'y' && k != 'Y')
        {
            ed_redraw_all(e);
            return;
        }
    }

    int cols = term_cols();
    int maxw = 0;
    const char **disp = xmalloc((size_t)c->n * sizeof(char *));
    for (int i = 0; i < c->n; i++)
    {
        const char *d = c->v[i];
        if (kind == 0)
        {
            size_t l = strlen(d);
            const char *end = (l && d[l - 1] == '/') ? d + l - 1 : d + l;
            const char *sl = end;
            while (sl > d && sl[-1] != '/')
                sl--;
            d = sl;
        }
        disp[i] = d;
        int w = text_width(d, strlen(d));
        if (w > maxw)
            maxw = w;
    }
    int colw = maxw + 2;
    int ncols = cols / colw;
    if (ncols < 1)
        ncols = 1;
    int nrows = (c->n + ncols - 1) / ncols;

    sbuf_t o;
    sb_init(&o);
    for (int r = 0; r < nrows; r++)
    {
        for (int col = 0; col < ncols; col++)
        {
            int i = col * nrows + r;
            if (i >= c->n)
                break;
            const char *d = disp[i];
            size_t l = strlen(d);
            int isdir = kind == 0 && l && d[l - 1] == '/';
            if (isdir)
                sb_puts(&o, color_spec("bold blue"));
            sb_puts(&o, d);
            if (isdir)
                sb_puts(&o, c_reset());
            int pad = colw - text_width(d, l);
            if (col < ncols - 1)
                for (int k = 0; k < pad; k++)
                    sb_putc(&o, ' ');
        }
        sb_puts(&o, "\r\n");
    }
    write_all(STDOUT_FILENO, o.s, o.len);
    sb_free(&o);
    free(disp);
    ed_redraw_all(e);
}

static void complete(ed_t *e)
{
    const char *s = e->b.s;
    size_t pos = e->pos;

    /* find the word under the cursor and where its command starts */
    size_t ws = pos, wstart = 0;
    int in_word = 0, wordidx = 0, after_redir = 0;
    char q = 0;
    size_t first_s = 0, first_e = 0, prev_s = 0, prev_e = 0;
    int have_first = 0;

    for (size_t i = 0; i < pos; i++)
    {
        char c = s[i];
        if (q)
        {
            if (c == q)
                q = 0;
            else if (c == '\\' && q == '"' && i + 1 < pos)
                i++;
            continue;
        }
        if (isspace((unsigned char)c) || strchr("|;&<>(", c))
        {
            if (in_word)
            {
                in_word = 0;
                if (!after_redir)
                {
                    if (!have_first)
                    {
                        first_s = wstart;
                        first_e = i;
                        have_first = 1;
                    }
                    prev_s = wstart;
                    prev_e = i;
                    wordidx++;
                }
                after_redir = 0;
            }
            if (strchr("|;&(", c))
            {
                wordidx = 0;
                have_first = 0;
                after_redir = 0;
            }
            else if (c == '<' || c == '>')
                after_redir = 1;
            continue;
        }
        if (!in_word)
        {
            in_word = 1;
            wstart = i;
        }
        if (c == '\\' && i + 1 < pos)
            i++;
        else if (c == '\'' || c == '"')
            q = c;
    }
    ws = in_word ? wstart : pos;

    char first[64] = "", prev[64] = "";
    if (have_first)
        snprintf(first, sizeof(first), "%.*s", (int)(first_e - first_s), s + first_s);
    if (wordidx > 0)
        snprintf(prev, sizeof(prev), "%.*s", (int)(prev_e - prev_s), s + prev_s);

    int cmdpos = !after_redir && (wordidx == 0 || (wordidx > 0 && is_cmd_prefix(prev)));

    char qc = 0;
    const char *raw = s + ws;
    size_t rawlen = pos - ws;
    if (rawlen && (raw[0] == '"' || raw[0] == '\''))
    {
        qc = raw[0];
        raw++;
        rawlen--;
    }
    sbuf_t word;
    sb_init(&word);
    sb_puts(&word, "");
    if (qc == '\'')
        sb_putn(&word, raw, rawlen);
    else
        for (size_t i = 0; i < rawlen; i++)
        {
            if (raw[i] == '\\' && i + 1 < rawlen)
                i++;
            sb_putc(&word, raw[i]);
        }

    strvec_t c;
    sv_init(&c);
    int kind = 0;   /* 0 files, 1 commands, 2 variables, 3 words */

    if (!qc && word.s[0] == '$')
    {
        kind = 2;
        collect_vars(word.s + 1, &c);
    }
    else if (cmdpos && !strchr(word.s, '/'))
    {
        kind = 1;
        collect_commands(word.s, &c);
        if (OPT(OPT_AUTOCD) && word.len)
            collect_files(word.s, 1, &c);
    }
    else if (!strcmp(first, "tsh") && wordidx == 1)
    {
        kind = 3;
        for (int i = 0; tsh_subs[i]; i++)
            if (starts_with(tsh_subs[i], word.s))
                sv_pushdup(&c, tsh_subs[i]);
    }
    else if (!strcmp(first, "tsh") && wordidx == 2 && !strcmp(prev, "theme"))
    {
        kind = 3;
        for (int i = 0; i < theme_count(); i++)
            if (starts_with(theme_at(i)->name, word.s))
                sv_pushdup(&c, theme_at(i)->name);
    }
    else if (!strcmp(first, "set") && wordidx >= 1)
    {
        kind = 3;
        for (int i = 0; i < OPT_COUNT; i++)
            if (starts_with(shopts[i].name, word.s))
                sv_pushdup(&c, shopts[i].name);
    }
    else if (wordidx >= 1 && (!strcmp(first, "help") || !strcmp(first, "type") || !strcmp(first, "which") ||
                              !strcmp(first, "man") || !strcmp(first, "builtin")))
    {
        kind = 1;
        collect_commands(word.s, &c);
    }
    else if (wordidx >= 1 && (!strcmp(first, "unalias") || !strcmp(first, "unfunction")))
    {
        kind = 3;
        int fn = !strcmp(first, "unfunction");
        int n = fn ? func_count() : alias_count();
        for (int i = 0; i < n; i++)
        {
            const char *nm = fn ? func_name(i) : alias_name(i);
            if (starts_with(nm, word.s))
                sv_pushdup(&c, nm);
        }
    }
    else
    {
        int dirs_only = !strcmp(first, "cd") || !strcmp(first, "pushd") || !strcmp(first, "rmdir");
        collect_files(word.s, dirs_only, &c);
    }

    sv_sort_unique(&c);

    if (c.n == 0)
        write_all(STDOUT_FILENO, "\a", 1);
    else if (c.n == 1)
    {
        sbuf_t rep;
        sb_init(&rep);
        sb_puts(&rep, "");
        build_replacement(&rep, c.v[0], qc, kind == 2, 1);
        ed_delete(e, ws, pos);
        e->pos = ws;
        ed_insert(e, rep.s, rep.len);
        sb_free(&rep);
        refresh(e);
    }
    else
    {
        size_t lcp = strlen(c.v[0]);
        for (int i = 1; i < c.n; i++)
        {
            size_t k = 0;
            while (k < lcp && c.v[i][k] == c.v[0][k])
                k++;
            lcp = k;
        }
        while (lcp > 0 && ((unsigned char)c.v[0][lcp] & 0xC0) == 0x80)
            lcp--;
        if (lcp > word.len)
        {
            char *pre = xstrndup(c.v[0], lcp);
            sbuf_t rep;
            sb_init(&rep);
            sb_puts(&rep, "");
            build_replacement(&rep, pre, qc, kind == 2, 0);
            ed_delete(e, ws, pos);
            e->pos = ws;
            ed_insert(e, rep.s, rep.len);
            sb_free(&rep);
            free(pre);
            refresh(e);
        }
        else
            show_list(e, &c, kind);
    }

    sv_free(&c);
    sb_free(&word);
}

/* ================================================================== */
/* misc actions                                                       */
/* ================================================================== */

static void edit_in_editor(ed_t *e)
{
    char path[] = "/tmp/tinyshell-edit-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
        return;
    write_all(fd, e->b.s, e->b.len);
    write_all(fd, "\n", 1);
    close(fd);

    ed_below(e);
    raw_disable();

    const char *ed = getenv("VISUAL");
    if (!ed || !*ed)
        ed = getenv("EDITOR");
    if (!ed || !*ed)
        ed = "vi";
    char cmd[PATH_MAX + 256];
    snprintf(cmd, sizeof(cmd), "%s %s", ed, path);

    pid_t pid = fork();
    if (pid == 0)
    {
        signal(SIGINT, SIG_DFL);
        signal(SIGTSTP, SIG_DFL);
        signal(SIGTTIN, SIG_DFL);
        signal(SIGTTOU, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    if (pid > 0)
    {
        int st;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
            ;
    }

    FILE *f = fopen(path, "r");
    if (f)
    {
        sbuf_t b;
        sb_init(&b);
        sb_puts(&b, "");
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
            sb_putn(&b, buf, n);
        fclose(f);
        while (b.len && (b.s[b.len - 1] == '\n' || b.s[b.len - 1] == '\r'))
            b.s[--b.len] = '\0';
        ed_set(e, b.s);
        sb_free(&b);
    }
    unlink(path);

    raw_enable();
    ed_redraw_all(e);
}

static void read_paste(ed_t *e)
{
    static const char end[] = "\033[201~";
    sbuf_t p;
    sb_init(&p);
    sb_puts(&p, "");
    size_t matched = 0;
    for (;;)
    {
        int c = read_byte();
        if (c < 0)
        {
            if (c == -2)
                continue;
            break;
        }
        if ((char)c == end[matched])
        {
            if (++matched == sizeof(end) - 1)
                break;
            continue;
        }
        if (matched)
        {
            sb_putn(&p, end, matched);
            matched = 0;
            if ((char)c == end[0])
            {
                matched = 1;
                continue;
            }
        }
        sb_putc(&p, c == '\r' ? '\n' : (char)c);
    }
    while (p.len && p.s[p.len - 1] == '\n')
        p.s[--p.len] = '\0';
    ed_insert(e, p.s, p.len);
    sb_free(&p);
}

static int is_wordc(char c)
{
    return isalnum((unsigned char)c) || c == '_' || ((unsigned char)c & 0x80);
}

static size_t word_left(ed_t *e)
{
    size_t p = e->pos;
    while (p > 0 && !is_wordc(e->b.s[p - 1]))
        p--;
    while (p > 0 && is_wordc(e->b.s[p - 1]))
        p--;
    return p;
}

static size_t word_right(ed_t *e)
{
    size_t p = e->pos;
    while (p < e->b.len && !is_wordc(e->b.s[p]))
        p++;
    while (p < e->b.len && is_wordc(e->b.s[p]))
        p++;
    return p;
}

/* ================================================================== */
/* main entry                                                         */
/* ================================================================== */

static char *read_plain(const char *prompt)
{
    if (sh.interactive && prompt && *prompt)
    {
        fputs(prompt, stdout);
        fflush(stdout);
    }
    /* byte at a time, so commands we run still see the rest of stdin */
    sbuf_t b;
    sb_init(&b);
    sb_puts(&b, "");
    int got = 0;
    for (;;)
    {
        char c;
        ssize_t r = read(STDIN_FILENO, &c, 1);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got = 1;
        if (c == '\n')
            break;
        sb_putc(&b, c);
    }
    if (!got)
    {
        sb_free(&b);
        return NULL;
    }
    return sb_steal(&b);
}

static char *finish(ed_t *e, const char *tail)
{
    e->pos = e->b.len;
    e->nosugg = 1;
    refresh(e);
    write_all(STDOUT_FILENO, tail, strlen(tail));
    raw_disable();
    free(e->hsaved);
    return sb_steal(&e->b);
}

char *read_line(const char *prompt)
{
    input_cancelled = 0;
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        return read_plain(prompt);

    ed_t e;
    memset(&e, 0, sizeof(e));
    sb_init(&e.b);
    sb_puts(&e.b, "");
    const char *nl = strrchr(prompt, '\n');
    e.head = prompt;
    e.headlen = nl ? (size_t)(nl - prompt + 1) : 0;
    e.plast = nl ? nl + 1 : prompt;
    e.pw = text_width(e.plast, strlen(e.plast));
    e.hidx = hist_n;

    raw_enable();
    ed_redraw_all(&e);

    for (;;)
    {
        int k = read_key();

        switch (k)
        {
            case K_EOF:
                raw_disable();
                free(e.hsaved);
                sb_free(&e.b);
                return NULL;

            case K_RESIZE:
                sh_got_sigwinch = 0;
                refresh(&e);
                break;

            case '\r':
            case '\n':
                return finish(&e, "\r\n");

            case 3:   /* Ctrl+C */
                input_cancelled = 1;
                free(finish(&e, "^C\r\n"));
                return xstrdup("");

            case 4:   /* Ctrl+D */
                if (e.b.len == 0)
                {
                    write_all(STDOUT_FILENO, "\r\n", 2);
                    raw_disable();
                    free(e.hsaved);
                    sb_free(&e.b);
                    return NULL;
                }
                ed_delete(&e, e.pos, ed_next(&e, e.pos));
                refresh(&e);
                break;

            case 1: case K_HOME:   /* Ctrl+A */
                e.pos = 0;
                refresh(&e);
                break;

            case 5: case K_END:    /* Ctrl+E */
            {
                const char *s = find_suggestion(&e);
                if (s && e.pos == e.b.len)
                    ed_insert(&e, s, strlen(s));
                e.pos = e.b.len;
                refresh(&e);
                break;
            }

            case 2: case K_LEFT:   /* Ctrl+B */
                e.pos = ed_prev(&e, e.pos);
                refresh(&e);
                break;

            case 6: case K_RIGHT:  /* Ctrl+F */
            {
                const char *s = find_suggestion(&e);
                if (s && e.pos == e.b.len)
                    ed_insert(&e, s, strlen(s));
                else
                    e.pos = ed_next(&e, e.pos);
                refresh(&e);
                break;
            }

            case K_WLEFT:
                e.pos = word_left(&e);
                refresh(&e);
                break;

            case K_WRIGHT:
            {
                const char *s = find_suggestion(&e);
                if (s && e.pos == e.b.len)
                {
                    /* accept one word of the suggestion */
                    size_t i = 0, n = strlen(s);
                    while (i < n && !is_wordc(s[i])) i++;
                    while (i < n && is_wordc(s[i])) i++;
                    ed_insert(&e, s, i);
                }
                else
                    e.pos = word_right(&e);
                refresh(&e);
                break;
            }

            case 127: case 8:      /* Backspace */
                if (e.pos > 0)
                {
                    ed_delete(&e, ed_prev(&e, e.pos), e.pos);
                    refresh(&e);
                }
                break;

            case K_DEL:
                ed_delete(&e, e.pos, ed_next(&e, e.pos));
                refresh(&e);
                break;

            case 11:   /* Ctrl+K */
                ed_kill(&e, e.pos, e.b.len);
                refresh(&e);
                break;

            case 21:   /* Ctrl+U */
                ed_kill(&e, 0, e.pos);
                refresh(&e);
                break;

            case 23:   /* Ctrl+W */
            {
                size_t p = e.pos;
                while (p > 0 && isspace((unsigned char)e.b.s[p - 1])) p--;
                while (p > 0 && !isspace((unsigned char)e.b.s[p - 1])) p--;
                ed_kill(&e, p, e.pos);
                refresh(&e);
                break;
            }

            case K_WDEL_BACK:
                ed_kill(&e, word_left(&e), e.pos);
                refresh(&e);
                break;

            case K_WDEL_FWD:
                ed_kill(&e, e.pos, word_right(&e));
                refresh(&e);
                break;

            case 25:   /* Ctrl+Y */
                if (killbuf)
                {
                    ed_insert(&e, killbuf, strlen(killbuf));
                    refresh(&e);
                }
                break;

            case 20:   /* Ctrl+T */
                if (e.pos > 0 && e.b.len > 1)
                {
                    if (e.pos == e.b.len)
                        e.pos--;
                    char t = e.b.s[e.pos - 1];
                    e.b.s[e.pos - 1] = e.b.s[e.pos];
                    e.b.s[e.pos] = t;
                    e.pos++;
                    refresh(&e);
                }
                break;

            case 12:   /* Ctrl+L */
                write_all(STDOUT_FILENO, "\033[H\033[2J", 7);
                ed_redraw_all(&e);
                break;

            case 16: case K_UP:     /* Ctrl+P */
                hist_move(&e, -1);
                refresh(&e);
                break;

            case 14: case K_DOWN:   /* Ctrl+N */
                hist_move(&e, 1);
                refresh(&e);
                break;

            case 18:   /* Ctrl+R */
                if (reverse_search(&e))
                    return finish(&e, "\r\n");
                refresh(&e);
                break;

            case 9:    /* Tab */
                complete(&e);
                break;

            case 24:   /* Ctrl+X prefix */
            {
                int k2 = read_key();
                if (k2 == 5)   /* Ctrl+X Ctrl+E */
                    edit_in_editor(&e);
                break;
            }

            case K_LASTARG:
                if (hist_n)
                {
                    size_t n;
                    const char *w = last_word(hist[hist_n - 1], &n);
                    ed_insert(&e, w, n);
                    refresh(&e);
                }
                break;

            case K_ALT_ENTER:
                ed_insert(&e, "\n", 1);
                refresh(&e);
                break;

            case K_PASTE:
                read_paste(&e);
                refresh(&e);
                break;

            default:
                if (k >= 32 && k < 256 && k != 127)
                {
                    char ch = (char)k;
                    ed_insert(&e, &ch, 1);
                    /* only redraw once a full UTF-8 character is in */
                    unsigned char uc = (unsigned char)ch;
                    if (uc < 0x80 || (uc & 0xC0) == 0x80)
                    {
                        size_t p = e.pos;
                        while (p > 0 && ((unsigned char)e.b.s[p - 1] & 0xC0) == 0x80)
                            p--;
                        unsigned char lead = p > 0 ? (unsigned char)e.b.s[p - 1] : 0;
                        size_t have = e.pos - (p > 0 ? p - 1 : 0);
                        size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
                        if (uc < 0x80 || have >= need)
                            refresh(&e);
                    }
                }
                break;
        }
    }
}
