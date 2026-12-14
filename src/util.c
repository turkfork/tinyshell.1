#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#include <pwd.h>
#include <sys/stat.h>

#include "../include/util.h"

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p)
    {
        perror("tinyshell: malloc");
        exit(1);
    }
    return p;
}

void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
    {
        perror("tinyshell: realloc");
        exit(1);
    }
    return p;
}

char *xstrndup(const char *s, size_t n)
{
    char *d = xmalloc(n + 1);
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

char *xstrdup(const char *s)
{
    return xstrndup(s, strlen(s));
}

/* ---------- sbuf ---------- */

void sb_init(sbuf_t *b)
{
    b->s = NULL;
    b->len = b->cap = 0;
}

void sb_reserve(sbuf_t *b, size_t extra)
{
    if (b->len + extra + 1 <= b->cap)
        return;
    size_t nc = b->cap ? b->cap * 2 : 64;
    while (nc < b->len + extra + 1)
        nc *= 2;
    b->s = xrealloc(b->s, nc);
    b->cap = nc;
}

void sb_putn(sbuf_t *b, const char *s, size_t n)
{
    sb_reserve(b, n);
    if (n)
        memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = '\0';
}

void sb_putc(sbuf_t *b, char c)
{
    sb_putn(b, &c, 1);
}

void sb_puts(sbuf_t *b, const char *s)
{
    sb_putn(b, s, strlen(s));
}

void sb_printf(sbuf_t *b, const char *fmt, ...)
{
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n > 0)
    {
        sb_reserve(b, (size_t)n);
        vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap2);
        b->len += (size_t)n;
    }
    va_end(ap2);
}

void sb_clear(sbuf_t *b)
{
    b->len = 0;
    if (b->s)
        b->s[0] = '\0';
}

char *sb_steal(sbuf_t *b)
{
    char *s = b->s ? b->s : xstrdup("");
    sb_init(b);
    return s;
}

void sb_free(sbuf_t *b)
{
    free(b->s);
    sb_init(b);
}

/* ---------- strvec ---------- */

void sv_init(strvec_t *v)
{
    v->v = NULL;
    v->n = v->cap = 0;
}

static void sv_grow(strvec_t *v, int need)
{
    if (need <= v->cap)
        return;
    int nc = v->cap ? v->cap * 2 : 8;
    while (nc < need)
        nc *= 2;
    v->v = xrealloc(v->v, (size_t)nc * sizeof(char *));
    v->cap = nc;
}

void sv_push(strvec_t *v, char *s)
{
    sv_grow(v, v->n + 2);
    v->v[v->n++] = s;
    v->v[v->n] = NULL;
}

void sv_pushdup(strvec_t *v, const char *s)
{
    sv_push(v, xstrdup(s));
}

char **sv_finish(strvec_t *v)
{
    sv_grow(v, v->n + 1);
    v->v[v->n] = NULL;
    char **r = v->v;
    sv_init(v);
    return r;
}

void sv_free(strvec_t *v)
{
    for (int i = 0; i < v->n; i++)
        free(v->v[i]);
    free(v->v);
    sv_init(v);
}

static int cmpstr(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

void sv_sort_unique(strvec_t *v)
{
    if (v->n < 2)
        return;
    qsort(v->v, (size_t)v->n, sizeof(char *), cmpstr);
    int j = 1;
    for (int i = 1; i < v->n; i++)
    {
        if (strcmp(v->v[i], v->v[j - 1]) == 0)
            free(v->v[i]);
        else
            v->v[j++] = v->v[i];
    }
    v->n = j;
    v->v[j] = NULL;
}

void free_argv(char **v)
{
    if (!v)
        return;
    for (int i = 0; v[i]; i++)
        free(v[i]);
    free(v);
}

/* ---------- misc ---------- */

int is_valid_name(const char *s, size_t n)
{
    if (n == 0 || !(isalpha((unsigned char)s[0]) || s[0] == '_'))
        return 0;
    for (size_t i = 1; i < n; i++)
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_'))
            return 0;
    return 1;
}

static int is_exec_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

char *find_in_path(const char *name)
{
    if (!name || !*name)
        return NULL;
    if (strchr(name, '/'))
        return is_exec_file(name) ? xstrdup(name) : NULL;

    const char *path = getenv("PATH");
    if (!path)
        path = "/usr/local/bin:/usr/bin:/bin";

    char full[PATH_MAX];
    const char *p = path;
    while (1)
    {
        const char *e = strchr(p, ':');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == 0)
            snprintf(full, sizeof(full), "./%s", name);
        else
            snprintf(full, sizeof(full), "%.*s/%s", (int)n, p, name);
        if (is_exec_file(full))
            return xstrdup(full);
        if (!e)
            break;
        p = e + 1;
    }
    return NULL;
}

const char *home_dir(void)
{
    const char *h = getenv("HOME");
    if (h && *h)
        return h;
    struct passwd *pw = getpwuid(getuid());
    return pw ? pw->pw_dir : "/";
}

char *join_args(char **args, const char *sep)
{
    sbuf_t b;
    sb_init(&b);
    sb_puts(&b, "");
    for (int i = 0; args && args[i]; i++)
    {
        if (i)
            sb_puts(&b, sep);
        sb_puts(&b, args[i]);
    }
    return sb_steal(&b);
}

int starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

void tilde_path(const char *path, char *out, size_t n)
{
    const char *home = home_dir();
    size_t hl = strlen(home);
    if (hl > 1 && strncmp(path, home, hl) == 0 && (path[hl] == '/' || path[hl] == '\0'))
        snprintf(out, n, "~%s", path + hl);
    else
        snprintf(out, n, "%s", path);
}

int write_all(int fd, const char *s, size_t n)
{
    while (n > 0)
    {
        ssize_t w = write(fd, s, n);
        if (w < 0)
        {
            if (errno == EINTR)
                continue;
            return -1;
        }
        s += w;
        n -= (size_t)w;
    }
    return 0;
}
