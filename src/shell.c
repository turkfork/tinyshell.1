/*
 * shell.c — the layer between a line of text and pipelines:
 * ; && || & separators, comments, aliases, functions, `time`, `!`,
 * scripts/rc files, command substitution and shell options.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <sys/resource.h>

#include "../include/shell.h"
#include "../include/util.h"
#include "../include/parser.h"
#include "../include/executor.h"
#include "../include/command.h"
#include "../include/builtins.h"
#include "../include/color.h"

shell_t sh;
volatile sig_atomic_t sh_got_sigint = 0;
volatile sig_atomic_t sh_got_sigwinch = 0;

shopt_t shopts[OPT_COUNT] = {
    [OPT_AUTOCD]          = {"autocd",          1, "type a directory's name to cd into it"},
    [OPT_HIGHLIGHT]       = {"highlight",       1, "syntax-highlight the command line while typing"},
    [OPT_AUTOSUGGEST]     = {"autosuggest",     1, "suggest from history as you type (accept with →)"},
    [OPT_HISTIGNORESPACE] = {"histignorespace", 1, "don't save commands that start with a space"},
    [OPT_HISTDEDUP]       = {"histdedup",       1, "remove older duplicates from history"},
    [OPT_NOTIFY]          = {"notify",          1, "report finished background jobs"},
    [OPT_ERREXIT]         = {"errexit",         0, "exit when a command fails (set -e)"},
    [OPT_XTRACE]          = {"xtrace",          0, "print commands before running them (set -x)"},
    [OPT_NOCLOBBER]       = {"noclobber",       0, "don't let > overwrite files; use >| to force"},
    [OPT_TITLE]           = {"title",           0, "show the current directory in the terminal title"},
    [OPT_COLOR]           = {"color",           1, "use colors"},
};

int opt_find(const char *name)
{
    for (int i = 0; i < OPT_COUNT; i++)
        if (strcmp(shopts[i].name, name) == 0)
            return i;
    return -1;
}

/* ------------------------------------------------------------------ */
/* name → value tables for aliases and functions                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char *k, *v;
} kv_t;

typedef struct {
    kv_t *e;
    int n, cap;
} kvtab_t;

static kvtab_t aliases, funcs;

static int kv_idx(kvtab_t *t, const char *k)
{
    for (int i = 0; i < t->n; i++)
        if (strcmp(t->e[i].k, k) == 0)
            return i;
    return -1;
}

static void kv_set(kvtab_t *t, const char *k, const char *v)
{
    int i = kv_idx(t, k);
    if (i >= 0)
    {
        free(t->e[i].v);
        t->e[i].v = xstrdup(v);
        return;
    }
    if (t->n == t->cap)
    {
        t->cap = t->cap ? t->cap * 2 : 16;
        t->e = xrealloc(t->e, (size_t)t->cap * sizeof(kv_t));
    }
    t->e[t->n].k = xstrdup(k);
    t->e[t->n].v = xstrdup(v);
    t->n++;
}

static int kv_unset(kvtab_t *t, const char *k)
{
    int i = kv_idx(t, k);
    if (i < 0)
        return -1;
    free(t->e[i].k);
    free(t->e[i].v);
    memmove(t->e + i, t->e + i + 1, (size_t)(t->n - i - 1) * sizeof(kv_t));
    t->n--;
    return 0;
}

const char *alias_get(const char *name)
{
    int i = kv_idx(&aliases, name);
    return i < 0 ? NULL : aliases.e[i].v;
}
void alias_set(const char *name, const char *value) { kv_set(&aliases, name, value); }
int alias_unset(const char *name) { return kv_unset(&aliases, name); }
void alias_clear(void)
{
    while (aliases.n)
        kv_unset(&aliases, aliases.e[0].k);
}
int alias_count(void) { return aliases.n; }
const char *alias_name(int i) { return aliases.e[i].k; }
const char *alias_value(int i) { return aliases.e[i].v; }

const char *func_get(const char *name)
{
    int i = kv_idx(&funcs, name);
    return i < 0 ? NULL : funcs.e[i].v;
}
void func_set(const char *name, const char *body) { kv_set(&funcs, name, body); }
int func_unset(const char *name) { return kv_unset(&funcs, name); }
int func_count(void) { return funcs.n; }
const char *func_name(int i) { return funcs.e[i].k; }

int func_call(const char *name, char **args)
{
    const char *body = func_get(name);
    if (!body)
        return 127;
    if (sh.func_depth >= 100)
    {
        fprintf(stderr, "tinyshell: %s: maximum function nesting exceeded\n", name);
        return 1;
    }

    char *copy = xstrdup(body);   /* the function may redefine itself */
    char **saved = sh.pos;
    int savedn = sh.npos;
    int n = 0;
    while (args[n])
        n++;

    sh.pos = args;
    sh.npos = n;
    sh.func_depth++;
    int st = run_line(copy);
    sh.func_depth--;
    sh.func_return = 0;
    sh.pos = saved;
    sh.npos = savedn;
    free(copy);
    return st;
}

void run_hook(const char *name, const char *arg)
{
    if (!func_get(name))
        return;
    char *args[3] = {(char *)name, (char *)arg, NULL};
    int saved = sh.last_status;
    func_call(name, args);
    sh.last_status = saved;
}

/* ------------------------------------------------------------------ */
/* splitting a line into ; && || & segments                           */
/* ------------------------------------------------------------------ */

typedef enum { C_SEQ, C_AND, C_OR } conn_t;

typedef struct {
    char *text;
    conn_t conn;   /* how this segment connects to the previous one */
    int bg;
} seg_t;

typedef struct {
    seg_t *v;
    int n, cap;
} segs_t;

static void seg_emit(segs_t *s, const char *a, const char *b, conn_t conn, int bg)
{
    while (a < b && isspace((unsigned char)*a))
        a++;
    while (b > a && isspace((unsigned char)b[-1]))
        b--;
    if (a == b)
        return;
    if (s->n == s->cap)
    {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->v = xrealloc(s->v, (size_t)s->cap * sizeof(seg_t));
    }
    s->v[s->n].text = xstrndup(a, (size_t)(b - a));
    s->v[s->n].conn = conn;
    s->v[s->n].bg = bg;
    s->n++;
}

static int word_boundary_before(const char *s, const char *p)
{
    return p == s || isspace((unsigned char)p[-1]) || strchr(";&|(", p[-1]);
}

static void split_segments(const char *s, segs_t *out)
{
    const char *p = s, *start = s;
    conn_t next = C_SEQ;
    int sq = 0, dq = 0;

    while (*p)
    {
        char c = *p;
        if (sq)
        {
            if (c == '\'')
                sq = 0;
            p++;
            continue;
        }
        if (c == '\\' && p[1])
        {
            p += 2;
            continue;
        }
        if (c == '$' && p[1] == '(')
        {
            const char *e = find_close_paren(p + 2);
            p = *e ? e + 1 : e;
            continue;
        }
        if (dq)
        {
            if (c == '"')
                dq = 0;
            p++;
            continue;
        }
        if (c == '(')
        {
            const char *e = find_close_paren(p + 1);
            p = *e ? e + 1 : e;
            continue;
        }
        if (c == '\'')
        {
            sq = 1;
            p++;
            continue;
        }
        if (c == '"')
        {
            dq = 1;
            p++;
            continue;
        }
        if (c == '#' && word_boundary_before(s, p))
        {
            seg_emit(out, start, p, next, 0);
            next = C_SEQ;
            while (*p && *p != '\n')
                p++;
            start = p;
            continue;
        }
        if (c == '\n')
        {
            /* a newline right after | && || continues the command */
            const char *b = p;
            while (b > start && isspace((unsigned char)b[-1]))
                b--;
            if ((b == start && next != C_SEQ) || (b > start && b[-1] == '|'))
            {
                p++;
                continue;
            }
        }
        if (c == ';' || c == '\n')
        {
            seg_emit(out, start, p, next, 0);
            next = C_SEQ;
            start = ++p;
            continue;
        }
        if (c == '&' && p[1] == '&')
        {
            seg_emit(out, start, p, next, 0);
            next = C_AND;
            p += 2;
            start = p;
            continue;
        }
        if (c == '|' && p[1] == '|')
        {
            seg_emit(out, start, p, next, 0);
            next = C_OR;
            p += 2;
            start = p;
            continue;
        }
        if (c == '&' && p[1] != '>' && !(p > s && (p[-1] == '>' || p[-1] == '<')))
        {
            seg_emit(out, start, p, next, 1);
            next = C_SEQ;
            start = ++p;
            continue;
        }
        p++;
    }
    seg_emit(out, start, p, next, 0);
}

/* ------------------------------------------------------------------ */
/* aliases                                                            */
/* ------------------------------------------------------------------ */

#define MAX_ACTIVE_ALIASES 32
static char *active_aliases[MAX_ACTIVE_ALIASES];
static int nactive_aliases = 0;

static int alias_is_active(const char *n)
{
    for (int i = 0; i < nactive_aliases; i++)
        if (strcmp(active_aliases[i], n) == 0)
            return 1;
    return 0;
}

static int alias_word_char(char c)
{
    return isalnum((unsigned char)c) || (c && strchr("_-.:/+@%,=!", c));
}

/* Expand aliases at every command position of a segment. NULL if nothing changed. */
static char *alias_expand(const char *s, strvec_t *used)
{
    if (aliases.n == 0)
        return NULL;

    sbuf_t out;
    sb_init(&out);
    sb_puts(&out, "");
    const char *p = s;
    int changed = 0, cmd_start = 1, sq = 0, dq = 0;

    while (*p)
    {
        if (cmd_start)
        {
            while (*p == ' ' || *p == '\t')
                sb_putc(&out, *p++);
            const char *w = p;
            while (alias_word_char(*p))
                p++;
            size_t wl = (size_t)(p - w);
            int end_ok = (*p == '\0' || isspace((unsigned char)*p) || strchr("|<>;&", *p));
            cmd_start = 0;
            if (wl > 0 && end_ok)
            {
                char *name = xstrndup(w, wl);
                const char *val = alias_get(name);
                if (val && !alias_is_active(name))
                {
                    sb_puts(&out, val);
                    changed = 1;
                    sv_push(used, name);
                    name = NULL;
                    size_t vl = strlen(val);
                    if (vl && (val[vl - 1] == ' ' || val[vl - 1] == '\t'))
                        cmd_start = 1;   /* `alias sudo='sudo '` expands the next word too */
                }
                else
                    sb_putn(&out, w, wl);
                free(name);
            }
            else
                sb_putn(&out, w, wl);
            continue;
        }

        char c = *p;
        if (sq)
        {
            if (c == '\'')
                sq = 0;
        }
        else if (c == '\\' && p[1])
        {
            sb_putn(&out, p, 2);
            p += 2;
            continue;
        }
        else if (c == '$' && p[1] == '(')
        {
            const char *e = find_close_paren(p + 2);
            size_t n = (size_t)((*e ? e + 1 : e) - p);
            sb_putn(&out, p, n);
            p += n;
            continue;
        }
        else if (dq)
        {
            if (c == '"')
                dq = 0;
        }
        else if (c == '\'')
            sq = 1;
        else if (c == '"')
            dq = 1;
        else if (c == '|')
            cmd_start = 1;
        sb_putc(&out, c);
        p++;
    }

    if (!changed)
    {
        sb_free(&out);
        return NULL;
    }
    return sb_steal(&out);
}

/* ------------------------------------------------------------------ */
/* running                                                            */
/* ------------------------------------------------------------------ */

static int run_line_d(const char *input, int depth);

static void xtrace(pipeline_t *pl)
{
    const char *d = color_spec_fd(2, "dim");
    fprintf(stderr, "%s+", d);
    for (int i = 0; i < pl->ncommands; i++)
    {
        command_t *c = &pl->commands[i];
        if (i)
            fprintf(stderr, " |");
        for (int j = 0; c->assigns[j]; j++)
            fprintf(stderr, " %s", c->assigns[j]);
        for (int j = 0; c->args[j]; j++)
            fprintf(stderr, " %s", c->args[j]);
    }
    fprintf(stderr, "%s\n", c_reset_fd(2));
}

static int exec_top(pipeline_t *pl, int bg, const char *text)
{
    if (OPT(OPT_XTRACE))
        xtrace(pl);

    if (pl->ncommands == 1 && !bg && OPT(OPT_AUTOCD))
    {
        command_t *c = &pl->commands[0];
        if (c->args[0] && !c->args[1] && c->nredirs == 0 && !c->assigns[0] &&
            !is_internal(c->args[0]))
        {
            struct stat st;
            if (stat(c->args[0], &st) == 0 && S_ISDIR(st.st_mode))
            {
                char *found = strchr(c->args[0], '/') ? NULL : find_in_path(c->args[0]);
                if (!found)
                {
                    char *cdargs[] = {"cd", c->args[0], NULL};
                    return builtin_cd(cdargs);
                }
                free(found);
            }
        }
    }

    return execute_pipeline(pl, bg, text);
}

static double tv_secs(struct timeval tv)
{
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

static int run_segment(const char *text, int bg, int depth)
{
    const char *t = text;
    int timed = 0, negate = 0;

    for (;;)
    {
        while (isspace((unsigned char)*t))
            t++;
        if (starts_with(t, "time") && (t[4] == '\0' || isspace((unsigned char)t[4])))
        {
            timed = 1;
            t += 4;
            continue;
        }
        if (t[0] == '!' && (t[1] == '\0' || isspace((unsigned char)t[1])))
        {
            negate = !negate;
            t += 1;
            continue;
        }
        break;
    }

    struct timeval t0, t1;
    struct rusage r0, r1;
    if (timed)
    {
        gettimeofday(&t0, NULL);
        getrusage(RUSAGE_CHILDREN, &r0);
    }

    int status;
    strvec_t used;
    sv_init(&used);
    char *expanded = alias_expand(t, &used);

    if (expanded)
    {
        int pushed = 0;
        for (int i = 0; i < used.n && nactive_aliases < MAX_ACTIVE_ALIASES; i++)
        {
            active_aliases[nactive_aliases++] = used.v[i];
            pushed++;
        }
        sbuf_t b;
        sb_init(&b);
        sb_puts(&b, expanded);
        if (bg)
            sb_puts(&b, " &");
        status = run_line_d(b.s, depth + 1);
        sb_free(&b);
        nactive_aliases -= pushed;
        free(expanded);
    }
    else if (*t == '\0')
        status = sh.last_status;
    else
    {
        pipeline_t pl;
        if (parse_pipeline(t, &pl) != 0)
            status = 2;
        else
        {
            status = pl.ncommands ? exec_top(&pl, bg, t) : 0;
            free_pipeline(&pl);
        }
    }
    sv_free(&used);

    if (timed)
    {
        gettimeofday(&t1, NULL);
        getrusage(RUSAGE_CHILDREN, &r1);
        fprintf(stderr, "\n%sreal%s  %.3fs\n%suser%s  %.3fs\n%ssys%s   %.3fs\n",
                color_spec_fd(2, "bold"), c_reset_fd(2), tv_secs(t1) - tv_secs(t0),
                color_spec_fd(2, "bold"), c_reset_fd(2), tv_secs(r1.ru_utime) - tv_secs(r0.ru_utime),
                color_spec_fd(2, "bold"), c_reset_fd(2), tv_secs(r1.ru_stime) - tv_secs(r0.ru_stime));
    }

    if (negate)
        status = !status;
    return status;
}

static int run_line_d(const char *input, int depth)
{
    if (depth > 32)
    {
        fprintf(stderr, "tinyshell: alias expansion too deep\n");
        return 1;
    }

    segs_t segs = {NULL, 0, 0};
    split_segments(input, &segs);

    int status = 0;
    for (int i = 0; i < segs.n; i++)
    {
        if (segs.v[i].conn == C_AND && status != 0)
            continue;
        if (segs.v[i].conn == C_OR && status == 0)
            continue;

        status = run_segment(segs.v[i].text, segs.v[i].bg, depth);
        sh.last_status = status;

        if (sh.func_return)
            break;

        if (OPT(OPT_ERREXIT) && status != 0 && !segs.v[i].bg &&
            !(i + 1 < segs.n && segs.v[i + 1].conn != C_SEQ) &&
            !sh.interactive)
            exit(status);
    }

    for (int i = 0; i < segs.n; i++)
        free(segs.v[i].text);
    free(segs.v);
    return status;
}

int run_line(const char *input)
{
    return run_line_d(input, 0);
}

int line_incomplete(const char *s)
{
    int sq = 0, dq = 0;
    const char *p = s;
    while (*p)
    {
        char c = *p;
        if (sq)
        {
            if (c == '\'')
                sq = 0;
            p++;
            continue;
        }
        if (c == '\\')
        {
            if (!p[1])
                return 1;
            p += 2;
            continue;
        }
        if (c == '$' && p[1] == '(')
        {
            const char *e = find_close_paren(p + 2);
            if (!*e)
                return 1;
            p = e + 1;
            continue;
        }
        if (dq)
        {
            if (c == '"')
                dq = 0;
            p++;
            continue;
        }
        if (c == '#' && word_boundary_before(s, p))
        {
            while (*p && *p != '\n')
                p++;
            continue;
        }
        if (c == '(')
        {
            const char *e = find_close_paren(p + 1);
            if (!*e)
                return 1;
            p = e + 1;
            continue;
        }
        if (c == '\'')
            sq = 1;
        else if (c == '"')
            dq = 1;
        p++;
    }
    if (sq || dq)
        return 1;

    const char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        e--;
    if (e > s && e[-1] == '|')
        return 1;
    if (e - s >= 2 && e[-1] == '&' && e[-2] == '&')
        return 1;
    return 0;
}

int run_file(const char *path, char **args)
{
    FILE *f = fopen(path, "r");
    if (!f)
    {
        fprintf(stderr, "tinyshell: %s: %s\n", path, strerror(errno));
        return 127;
    }

    char **saved = sh.pos;
    int savedn = sh.npos;
    if (args)
    {
        int n = 0;
        while (args[n])
            n++;
        sh.pos = args;
        sh.npos = n;
    }

    sbuf_t acc;
    sb_init(&acc);
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    int status = 0;

    while ((n = getline(&line, &cap, f)) > 0)
    {
        if (line[n - 1] == '\n')
            line[--n] = '\0';
        if (acc.len)
            sb_putc(&acc, '\n');
        sb_puts(&acc, line);
        if (line_incomplete(acc.s))
            continue;
        status = run_line(acc.s);
        sb_clear(&acc);
    }
    if (acc.len)
        status = run_line(acc.s);

    free(line);
    sb_free(&acc);
    fclose(f);
    sh.pos = saved;
    sh.npos = savedn;
    return status;
}

char *capture_output(const char *cmd)
{
    int fd[2];
    if (pipe(fd) < 0)
        return xstrdup("");

    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0)
    {
        close(fd[0]);
        close(fd[1]);
        return xstrdup("");
    }
    if (pid == 0)
    {
        close(fd[0]);
        dup2(fd[1], STDOUT_FILENO);
        close(fd[1]);
        sh.interactive = 0;
        signal(SIGINT, SIG_DFL);
        signal(SIGTSTP, SIG_DFL);
        int st = run_line(cmd);
        fflush(stdout);
        _exit(st);
    }

    close(fd[1]);
    sbuf_t out;
    sb_init(&out);
    sb_puts(&out, "");
    char buf[4096];
    ssize_t r;
    while ((r = read(fd[0], buf, sizeof(buf))) != 0)
    {
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            break;
        }
        sb_putn(&out, buf, (size_t)r);
    }
    close(fd[0]);

    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    return sb_steal(&out);
}

char *rc_path(void)
{
    const char *rc = getenv("TINYSHELL_RC");
    if (rc && *rc)
        return xstrdup(rc);
    sbuf_t b;
    sb_init(&b);
    sb_printf(&b, "%s/.tinyshellrc", home_dir());
    return sb_steal(&b);
}
