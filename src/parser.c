/*
 * parser.c — turns one pipeline ("a | b > f") into command structures,
 * performing all word expansions along the way:
 *
 *   quotes ' " and \ escapes, $VAR ${VAR} ${VAR:-x} ${#VAR} ${VAR#pat} ...,
 *   $? $$ $! $# $@ $0-$9, $(command), $((arithmetic)), ~, globs * ? [..],
 *   field splitting of unquoted expansions, NAME=value prefixes,
 *   redirections < > >> >| 2> 2>> &> &>> n>&m n>&- <<<
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <glob.h>
#include <fnmatch.h>
#include <unistd.h>

#include "../include/command.h"
#include "../include/parser.h"
#include "../include/shell.h"
#include "../include/util.h"

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

const char *find_close_paren(const char *p)
{
    int depth = 0, sq = 0, dq = 0;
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
        if (dq)
        {
            if (c == '"')
                dq = 0;
            p++;
            continue;
        }
        if (c == '\'')
            sq = 1;
        else if (c == '"')
            dq = 1;
        else if (c == '(')
            depth++;
        else if (c == ')')
        {
            if (depth == 0)
                return p;
            depth--;
        }
        p++;
    }
    return p;
}

/* Look up a parameter. Appends its value to out; returns 1 if it is set. */
static int get_param(const char *name, size_t n, sbuf_t *out)
{
    if (n == 1)
    {
        switch (name[0])
        {
            case '?':
                sb_printf(out, "%d", sh.last_status);
                return 1;
            case '$':
                sb_printf(out, "%d", (int)sh.pid);
                return 1;
            case '!':
                if (sh.last_bg_pid)
                {
                    sb_printf(out, "%d", (int)sh.last_bg_pid);
                    return 1;
                }
                return 0;
            case '#':
                sb_printf(out, "%d", sh.npos > 0 ? sh.npos - 1 : 0);
                return 1;
            case '@':
            case '*':
                for (int i = 1; i < sh.npos; i++)
                {
                    if (i > 1)
                        sb_putc(out, ' ');
                    sb_puts(out, sh.pos[i]);
                }
                return sh.npos > 1;
        }
    }

    if (isdigit((unsigned char)name[0]))
    {
        int idx = 0;
        for (size_t i = 0; i < n && isdigit((unsigned char)name[i]); i++)
            idx = idx * 10 + (name[i] - '0');
        if (idx < sh.npos && sh.pos[idx])
        {
            sb_puts(out, sh.pos[idx]);
            return 1;
        }
        return 0;
    }

    char *nm = xstrndup(name, n);
    const char *v = getenv(nm);
    free(nm);
    if (v)
    {
        sb_puts(out, v);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* arithmetic $(( ))                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *p;
    int err;
} arith_t;

static long ar_or(arith_t *a);

static void ar_ws(arith_t *a)
{
    while (isspace((unsigned char)*a->p))
        a->p++;
}

static long ar_primary(arith_t *a)
{
    ar_ws(a);
    if (*a->p == '(')
    {
        a->p++;
        long v = ar_or(a);
        ar_ws(a);
        if (*a->p == ')')
            a->p++;
        else
            a->err = 1;
        return v;
    }

    int dollar = 0;
    if (*a->p == '$')
    {
        dollar = 1;
        a->p++;
    }

    if (isdigit((unsigned char)*a->p) && !dollar)
    {
        char *end;
        long v = strtol(a->p, &end, 0);
        a->p = end;
        return v;
    }

    const char *s = a->p;
    if (dollar && (isdigit((unsigned char)*s) || strchr("?#$!", *s)))
        a->p++;
    else
        while (isalnum((unsigned char)*a->p) || *a->p == '_')
            a->p++;

    if (a->p == s)
    {
        a->err = 1;
        return 0;
    }

    sbuf_t v;
    sb_init(&v);
    get_param(s, (size_t)(a->p - s), &v);
    long r = v.s ? strtol(v.s, NULL, 0) : 0;
    sb_free(&v);
    return r;
}

static long ar_unary(arith_t *a)
{
    ar_ws(a);
    char c = *a->p;
    if (c == '-' || c == '+' || c == '!' || c == '~')
    {
        a->p++;
        long v = ar_unary(a);
        return c == '-' ? -v : c == '!' ? !v : c == '~' ? ~v : v;
    }
    return ar_primary(a);
}

static long ar_mul(arith_t *a)
{
    long v = ar_unary(a);
    for (;;)
    {
        ar_ws(a);
        char c = *a->p;
        if (c != '*' && c != '/' && c != '%')
            return v;
        a->p++;
        long r = ar_unary(a);
        if (c == '*')
            v *= r;
        else if (r == 0)
        {
            a->err = 2;
            return 0;
        }
        else
            v = c == '/' ? v / r : v % r;
    }
}

static long ar_add(arith_t *a)
{
    long v = ar_mul(a);
    for (;;)
    {
        ar_ws(a);
        char c = *a->p;
        if (c != '+' && c != '-')
            return v;
        a->p++;
        long r = ar_mul(a);
        v = c == '+' ? v + r : v - r;
    }
}

static long ar_rel(arith_t *a)
{
    long v = ar_add(a);
    for (;;)
    {
        ar_ws(a);
        if (a->p[0] == '<' && a->p[1] == '=') { a->p += 2; v = v <= ar_add(a); }
        else if (a->p[0] == '>' && a->p[1] == '=') { a->p += 2; v = v >= ar_add(a); }
        else if (a->p[0] == '<') { a->p++; v = v < ar_add(a); }
        else if (a->p[0] == '>') { a->p++; v = v > ar_add(a); }
        else return v;
    }
}

static long ar_eq(arith_t *a)
{
    long v = ar_rel(a);
    for (;;)
    {
        ar_ws(a);
        if (a->p[0] == '=' && a->p[1] == '=') { a->p += 2; v = v == ar_rel(a); }
        else if (a->p[0] == '!' && a->p[1] == '=') { a->p += 2; v = v != ar_rel(a); }
        else return v;
    }
}

static long ar_and(arith_t *a)
{
    long v = ar_eq(a);
    for (;;)
    {
        ar_ws(a);
        if (a->p[0] == '&' && a->p[1] == '&')
        {
            a->p += 2;
            long r = ar_eq(a);
            v = v && r;
        }
        else
            return v;
    }
}

static long ar_or(arith_t *a)
{
    long v = ar_and(a);
    for (;;)
    {
        ar_ws(a);
        if (a->p[0] == '|' && a->p[1] == '|')
        {
            a->p += 2;
            long r = ar_and(a);
            v = v || r;
        }
        else
            return v;
    }
}

long arith_eval(const char *expr, int *err)
{
    arith_t a = {expr, 0};
    long v = ar_or(&a);
    ar_ws(&a);
    if (*a.p && !a.err)
        a.err = 1;
    if (err)
        *err = a.err;
    return a.err ? 0 : v;
}

/* ------------------------------------------------------------------ */
/* $ expansion                                                        */
/* ------------------------------------------------------------------ */

static int expand_dollar(const char **pp, sbuf_t *dst);

/* Expand $ and strip quotes/backslashes in a small string (used for ${x:-word}). */
static void expand_into(const char *s, size_t n, sbuf_t *dst)
{
    char *copy = xstrndup(s, n);
    const char *p = copy;
    int sq = 0;
    while (*p)
    {
        if (sq)
        {
            if (*p == '\'')
                sq = 0;
            else
                sb_putc(dst, *p);
            p++;
        }
        else if (*p == '\'')
        {
            sq = 1;
            p++;
        }
        else if (*p == '"')
            p++;
        else if (*p == '\\' && p[1])
        {
            sb_putc(dst, p[1]);
            p += 2;
        }
        else if (*p == '$')
        {
            if (!expand_dollar(&p, dst))
            {
                sb_putc(dst, '$');
                p++;
            }
        }
        else
            sb_putc(dst, *p++);
    }
    free(copy);
}

/* Shortest (longest=0) or longest prefix/suffix removal using fnmatch patterns. */
static void trim_pattern(sbuf_t *dst, const char *val, const char *pat, int suffix, int longest)
{
    size_t n = strlen(val);
    if (!suffix)
    {
        for (size_t k = 0; k <= n; k++)
        {
            size_t i = longest ? n - k : k;
            char *pre = xstrndup(val, i);
            int m = fnmatch(pat, pre, 0) == 0;
            free(pre);
            if (m)
            {
                sb_puts(dst, val + i);
                return;
            }
        }
    }
    else
    {
        for (size_t k = 0; k <= n; k++)
        {
            size_t i = longest ? k : n - k;
            if (fnmatch(pat, val + i, 0) == 0)
            {
                sb_putn(dst, val, i);
                return;
            }
        }
    }
    sb_puts(dst, val);
}

static void expand_brace(const char *in, size_t inl, sbuf_t *dst)
{
    if (inl > 1 && in[0] == '#')
    {
        sbuf_t v;
        sb_init(&v);
        get_param(in + 1, inl - 1, &v);
        size_t chars = 0;
        for (size_t i = 0; i < v.len; i++)
            if (((unsigned char)v.s[i] & 0xC0) != 0x80)
                chars++;
        sb_printf(dst, "%zu", chars);
        sb_free(&v);
        return;
    }

    size_t nl = 0;
    if (inl && strchr("?$!#@*", in[0]))
        nl = 1;
    else
        while (nl < inl && (isalnum((unsigned char)in[nl]) || in[nl] == '_'))
            nl++;

    if (nl == 0)
    {
        fprintf(stderr, "tinyshell: ${%.*s}: bad substitution\n", (int)inl, in);
        return;
    }

    sbuf_t v;
    sb_init(&v);
    sb_puts(&v, "");
    int set = get_param(in, nl, &v);
    const char *op = in + nl;
    size_t oplen = inl - nl;

    if (oplen == 0)
    {
        sb_puts(dst, v.s);
        sb_free(&v);
        return;
    }

    int colon = op[0] == ':';
    char kind = op[colon];
    const char *word = op + colon + 1;
    size_t wl = (size_t)((in + inl) - word);
    if (colon && oplen < 2)
        kind = 0;
    int use = colon ? (set && v.len > 0) : set;

    switch (kind)
    {
        case '-':
            if (use)
                sb_puts(dst, v.s);
            else
                expand_into(word, wl, dst);
            break;
        case '=':
            if (use)
                sb_puts(dst, v.s);
            else
            {
                sbuf_t w;
                sb_init(&w);
                sb_puts(&w, "");
                expand_into(word, wl, &w);
                if (is_valid_name(in, nl))
                {
                    char *name = xstrndup(in, nl);
                    setenv(name, w.s, 1);
                    free(name);
                }
                sb_puts(dst, w.s);
                sb_free(&w);
            }
            break;
        case '+':
            if (use)
                expand_into(word, wl, dst);
            break;
        case '?':
            if (use)
                sb_puts(dst, v.s);
            else if (wl)
                fprintf(stderr, "tinyshell: %.*s: %.*s\n", (int)nl, in, (int)wl, word);
            else
                fprintf(stderr, "tinyshell: %.*s: parameter not set\n", (int)nl, in);
            break;
        case '#':
        case '%':
            if (colon)
                goto bad;
            {
                int longest = (wl > 0 && word[0] == kind);
                const char *pw = longest ? word + 1 : word;
                size_t pl = longest ? wl - 1 : wl;
                sbuf_t pat;
                sb_init(&pat);
                sb_puts(&pat, "");
                expand_into(pw, pl, &pat);
                trim_pattern(dst, v.s, pat.s, kind == '%', longest);
                sb_free(&pat);
            }
            break;
        default:
        bad:
            fprintf(stderr, "tinyshell: ${%.*s}: bad substitution\n", (int)inl, in);
            break;
    }
    sb_free(&v);
}

/* *pp points at '$'. Appends the expansion to dst and advances *pp.
 * Returns 0 (and leaves *pp alone) if this '$' starts no expansion. */
static int expand_dollar(const char **pp, sbuf_t *dst)
{
    const char *p = *pp + 1;

    if (p[0] == '(' && p[1] == '(')
    {
        const char *q = p + 2;
        int depth = 0;
        while (*q)
        {
            if (*q == '(')
                depth++;
            else if (*q == ')')
            {
                if (depth == 0)
                    break;
                depth--;
            }
            q++;
        }
        if (q[0] == ')' && q[1] == ')')
        {
            char *expr = xstrndup(p + 2, (size_t)(q - (p + 2)));
            int err;
            long v = arith_eval(expr, &err);
            if (err)
                fprintf(stderr, "tinyshell: $((%s)): %s\n", expr,
                        err == 2 ? "division by zero" : "syntax error");
            free(expr);
            sb_printf(dst, "%ld", v);
            *pp = q + 2;
            return 1;
        }
    }

    if (p[0] == '(')
    {
        const char *e = find_close_paren(p + 1);
        char *cmd = xstrndup(p + 1, (size_t)(e - (p + 1)));
        char *res = capture_output(cmd);
        free(cmd);
        size_t n = strlen(res);
        while (n && res[n - 1] == '\n')
            res[--n] = '\0';
        sb_puts(dst, res);
        free(res);
        *pp = *e ? e + 1 : e;
        return 1;
    }

    if (p[0] == '{')
    {
        const char *e = strchr(p, '}');
        if (!e)
            return 0;
        expand_brace(p + 1, (size_t)(e - p - 1), dst);
        *pp = e + 1;
        return 1;
    }

    if (*p && (strchr("?$!#@*", *p) || isdigit((unsigned char)*p)))
    {
        get_param(p, 1, dst);
        *pp = p + 1;
        return 1;
    }

    if (isalpha((unsigned char)*p) || *p == '_')
    {
        size_t n = 0;
        while (isalnum((unsigned char)p[n]) || p[n] == '_')
            n++;
        get_param(p, n, dst);
        *pp = p + n;
        return 1;
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* words                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *p;
    strvec_t *out;
    sbuf_t cur;     /* the word's value */
    sbuf_t pat;     /* the word as a glob pattern (quoted parts escaped) */
    int have;       /* word exists even if empty ("") */
    int globby;     /* unquoted * ? [ seen */
    int noglob;
} wordctx_t;

static int is_meta(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '|' || c == '<' || c == '>';
}

static void raw_putc(wordctx_t *w, char c)
{
    sb_putc(&w->cur, c);
    sb_putc(&w->pat, c);
    w->have = 1;
}

static void lit_putc(wordctx_t *w, char c)
{
    sb_putc(&w->cur, c);
    if (c == '*' || c == '?' || c == '[' || c == ']' || c == '\\')
        sb_putc(&w->pat, '\\');
    sb_putc(&w->pat, c);
    w->have = 1;
}

static void lit_puts(wordctx_t *w, const char *s)
{
    while (*s)
        lit_putc(w, *s++);
}

static void finish_field(wordctx_t *w)
{
    if (w->cur.len == 0 && !w->have)
        return;

    if (w->globby && !w->noglob)
    {
        glob_t g;
        memset(&g, 0, sizeof(g));
        if (glob(w->pat.s, 0, NULL, &g) == 0 && g.gl_pathc > 0)
        {
            for (size_t i = 0; i < g.gl_pathc; i++)
                sv_pushdup(w->out, g.gl_pathv[i]);
            globfree(&g);
            goto reset;
        }
        globfree(&g);
    }
    sv_pushdup(w->out, w->cur.s ? w->cur.s : "");

reset:
    sb_clear(&w->cur);
    sb_clear(&w->pat);
    w->have = 0;
    w->globby = 0;
}

/* Unquoted expansion results are split into fields on whitespace. */
static void split_into(wordctx_t *w, const char *s)
{
    for (; *s; s++)
    {
        if (*s == ' ' || *s == '\t' || *s == '\n')
        {
            if (w->cur.len || w->have)
                finish_field(w);
        }
        else
            lit_putc(w, *s);
    }
}

static int tilde_ok(char next)
{
    return next == '\0' || next == '/' || next == ':' || is_meta(next);
}

static int cur_is_assign_prefix(sbuf_t *cur)
{
    if (!cur->len)
        return 0;
    char *eq = memchr(cur->s, '=', cur->len);
    return eq && is_valid_name(cur->s, (size_t)(eq - cur->s));
}

static void read_word(wordctx_t *w)
{
    const char *p = w->p;

    while (*p && !is_meta(*p) && !(*p == '&' && p[1] == '>'))
    {
        char c = *p;

        if (c == '\\')
        {
            p++;
            if (*p == '\n')
            {
                p++;
                continue;
            }
            if (*p)
                lit_putc(w, *p++);
            continue;
        }

        if (c == '\'')
        {
            p++;
            w->have = 1;
            while (*p && *p != '\'')
                lit_putc(w, *p++);
            if (*p)
                p++;
            continue;
        }

        if (c == '"')
        {
            p++;
            w->have = 1;
            while (*p && *p != '"')
            {
                if (*p == '\\' && p[1] && strchr("\"\\$`\n", p[1]))
                {
                    if (p[1] != '\n')
                        lit_putc(w, p[1]);
                    p += 2;
                    continue;
                }
                if (p[0] == '$' && p[1] == '@')
                {
                    /* "$@" — one field per argument */
                    for (int i = 1; i < sh.npos; i++)
                    {
                        if (i > 1)
                            finish_field(w);
                        lit_puts(w, sh.pos[i]);
                    }
                    p += 2;
                    continue;
                }
                if (*p == '$')
                {
                    sbuf_t t;
                    sb_init(&t);
                    if (expand_dollar(&p, &t))
                        lit_puts(w, t.s ? t.s : "");
                    else
                        lit_putc(w, *p++);
                    sb_free(&t);
                    continue;
                }
                lit_putc(w, *p++);
            }
            if (*p)
                p++;
            continue;
        }

        if (c == '$')
        {
            sbuf_t t;
            sb_init(&t);
            if (expand_dollar(&p, &t))
                split_into(w, t.s ? t.s : "");
            else
                raw_putc(w, *p++);
            sb_free(&t);
            continue;
        }

        if (c == '~' && tilde_ok(p[1]) &&
            ((w->cur.len == 0 && !w->have) ||
             ((w->cur.s[w->cur.len - 1] == '=' || w->cur.s[w->cur.len - 1] == ':') &&
              cur_is_assign_prefix(&w->cur))))
        {
            lit_puts(w, home_dir());
            p++;
            continue;
        }

        if (c == '*' || c == '?' || c == '[')
            w->globby = 1;

        raw_putc(w, c);
        p++;
    }

    w->p = p;
    finish_field(w);
}

static void read_fields(const char **pp, strvec_t *out, int noglob)
{
    wordctx_t w;
    memset(&w, 0, sizeof(w));
    sb_init(&w.cur);
    sb_init(&w.pat);
    w.p = *pp;
    w.out = out;
    w.noglob = noglob;
    read_word(&w);
    *pp = w.p;
    sb_free(&w.cur);
    sb_free(&w.pat);
}

/* ------------------------------------------------------------------ */
/* pipelines                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    strvec_t args, assigns;
    redir_t *r;
    int nr, cap;
    char *subshell;
} cmdbuild_t;

static void add_redir(cmdbuild_t *b, int fd, redir_type_t t, char *target, int dupfd)
{
    if (b->nr == b->cap)
    {
        b->cap = b->cap ? b->cap * 2 : 4;
        b->r = xrealloc(b->r, (size_t)b->cap * sizeof(redir_t));
    }
    b->r[b->nr].fd = fd;
    b->r[b->nr].type = t;
    b->r[b->nr].target = target;
    b->r[b->nr].dupfd = dupfd;
    b->nr++;
}

static void build_free(cmdbuild_t *b)
{
    sv_free(&b->args);
    sv_free(&b->assigns);
    for (int i = 0; i < b->nr; i++)
        free(b->r[i].target);
    free(b->r);
    b->r = NULL;
    b->nr = b->cap = 0;
    free(b->subshell);
    b->subshell = NULL;
}

static void push_cmd(pipeline_t *pl, int *cap, cmdbuild_t *b)
{
    if (pl->ncommands == *cap)
    {
        *cap = *cap ? *cap * 2 : 4;
        pl->commands = xrealloc(pl->commands, (size_t)*cap * sizeof(command_t));
    }
    command_t *c = &pl->commands[pl->ncommands++];
    c->args = sv_finish(&b->args);
    c->assigns = sv_finish(&b->assigns);
    c->redirs = b->r;
    c->nredirs = b->nr;
    c->subshell = b->subshell;
    b->subshell = NULL;
    b->r = NULL;
    b->nr = b->cap = 0;
}

static int read_target(const char **pp, char **out)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p || is_meta(*p))
        return -1;
    strvec_t tmp;
    sv_init(&tmp);
    read_fields(&p, &tmp, 0);
    *pp = p;
    *out = join_args(tmp.v, " ");
    sv_free(&tmp);
    return 0;
}

static int raw_is_assign(const char *p)
{
    if (!(isalpha((unsigned char)*p) || *p == '_'))
        return 0;
    while (isalnum((unsigned char)*p) || *p == '_')
        p++;
    return *p == '=';
}

static void syntax_error(const char *near)
{
    fprintf(stderr, "tinyshell: syntax error near `%s'\n", near);
}

int parse_pipeline(const char *src, pipeline_t *pl)
{
    pl->commands = NULL;
    pl->ncommands = 0;
    int cap = 0;
    int err = 0;

    cmdbuild_t b;
    memset(&b, 0, sizeof(b));
    sv_init(&b.args);
    sv_init(&b.assigns);

    const char *p = src;

    for (;;)
    {
        while (*p == ' ' || *p == '\t' || *p == '\n')
            p++;

        if (!*p || *p == '|')
        {
            if (b.args.n == 0 && b.assigns.n == 0 && b.nr == 0 && !b.subshell)
            {
                if (*p == '|' || pl->ncommands > 0)
                {
                    syntax_error("|");
                    err = 1;
                }
                break;
            }
            push_cmd(pl, &cap, &b);
            if (!*p)
                break;
            p++;
            continue;
        }

        /* redirections */
        const char *q = p;
        int fd = -1;
        if (isdigit((unsigned char)*q))
        {
            const char *d = q;
            int v = 0;
            while (isdigit((unsigned char)*d))
                v = v * 10 + (*d++ - '0');
            if (*d == '>' || *d == '<')
            {
                fd = v;
                q = d;
            }
        }

        if (q[0] == '&' && q[1] == '>')
        {
            q += 2;
            int app = 0;
            if (*q == '>')
            {
                app = 1;
                q++;
            }
            p = q;
            char *t;
            if (read_target(&p, &t) < 0)
            {
                syntax_error("&>");
                err = 1;
                break;
            }
            add_redir(&b, 1, app ? R_APPEND : R_OUT, t, -1);
            add_redir(&b, 2, R_DUP, NULL, 1);
            continue;
        }

        if (*q == '>' || *q == '<')
        {
            redir_type_t t;
            if (*q == '>')
            {
                q++;
                if (fd < 0)
                    fd = 1;
                if (*q == '>') { t = R_APPEND; q++; }
                else if (*q == '|') { t = R_CLOBBER; q++; }
                else if (*q == '&') { t = R_DUP; q++; }
                else t = R_OUT;
            }
            else
            {
                q++;
                if (fd < 0)
                    fd = 0;
                if (q[0] == '<' && q[1] == '<') { t = R_HERESTR; q += 2; }
                else if (*q == '&') { t = R_DUP; q++; }
                else t = R_IN;
            }
            p = q;

            if (t == R_DUP)
            {
                while (*p == ' ' || *p == '\t')
                    p++;
                int dfd;
                if (*p == '-')
                {
                    dfd = -1;
                    p++;
                }
                else if (isdigit((unsigned char)*p))
                {
                    dfd = 0;
                    while (isdigit((unsigned char)*p))
                        dfd = dfd * 10 + (*p++ - '0');
                }
                else
                {
                    syntax_error(">&");
                    err = 1;
                    break;
                }
                add_redir(&b, fd, R_DUP, NULL, dfd);
                continue;
            }

            char *target;
            if (read_target(&p, &target) < 0)
            {
                syntax_error(*p ? (char[]){*p, 0} : "newline");
                err = 1;
                break;
            }
            add_redir(&b, fd, t, target, -1);
            continue;
        }

        /* ( subshell ) */
        if (*p == '(' && b.args.n == 0 && !b.subshell)
        {
            const char *e = find_close_paren(p + 1);
            if (!*e)
            {
                syntax_error("(");
                err = 1;
                break;
            }
            b.subshell = xstrndup(p + 1, (size_t)(e - p - 1));
            p = e + 1;
            continue;
        }
        if (b.subshell && *p != '>' && *p != '<' && !isdigit((unsigned char)*p))
        {
            syntax_error(p);
            err = 1;
            break;
        }

        /* words */
        const char *start = p;
        int assign = (b.args.n == 0 && raw_is_assign(p));
        strvec_t tmp;
        sv_init(&tmp);
        read_fields(&p, &tmp, assign);

        if (assign)
            sv_push(&b.assigns, join_args(tmp.v, " "));
        else
            for (int i = 0; i < tmp.n; i++)
                sv_pushdup(&b.args, tmp.v[i]);
        sv_free(&tmp);

        if (p == start)
        {
            /* stray character we can't tokenize — keep it literally */
            sv_push(&b.args, xstrndup(p, 1));
            p++;
        }
    }

    if (err)
    {
        build_free(&b);
        free_pipeline(pl);
        return -1;
    }
    build_free(&b);
    return 0;
}

void free_command(command_t *cmd)
{
    free_argv(cmd->args);
    free_argv(cmd->assigns);
    for (int i = 0; i < cmd->nredirs; i++)
        free(cmd->redirs[i].target);
    free(cmd->redirs);
    free(cmd->subshell);
    cmd->subshell = NULL;
    cmd->args = cmd->assigns = NULL;
    cmd->redirs = NULL;
    cmd->nredirs = 0;
}

void free_pipeline(pipeline_t *pl)
{
    for (int i = 0; i < pl->ncommands; i++)
        free_command(&pl->commands[i]);
    free(pl->commands);
    pl->commands = NULL;
    pl->ncommands = 0;
}
