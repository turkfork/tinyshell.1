#ifndef TSH_UTIL_H
#define TSH_UTIL_H

#include <stddef.h>

/* Growable string buffer. s is always NUL-terminated once anything is added. */
typedef struct {
    char *s;
    size_t len, cap;
} sbuf_t;

void sb_init(sbuf_t *b);
void sb_reserve(sbuf_t *b, size_t extra);
void sb_putc(sbuf_t *b, char c);
void sb_puts(sbuf_t *b, const char *s);
void sb_putn(sbuf_t *b, const char *s, size_t n);
void sb_printf(sbuf_t *b, const char *fmt, ...);
void sb_clear(sbuf_t *b);
char *sb_steal(sbuf_t *b);   /* returns the string (never NULL) and resets b */
void sb_free(sbuf_t *b);

/* Growable vector of owned strings. */
typedef struct {
    char **v;
    int n, cap;
} strvec_t;

void sv_init(strvec_t *v);
void sv_push(strvec_t *v, char *s);          /* takes ownership */
void sv_pushdup(strvec_t *v, const char *s);
char **sv_finish(strvec_t *v);               /* NULL-terminated array; v is reset */
void sv_free(strvec_t *v);
void sv_sort_unique(strvec_t *v);
void free_argv(char **v);

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);

int is_valid_name(const char *s, size_t n);
char *find_in_path(const char *name);        /* malloc'd full path or NULL */
const char *home_dir(void);
char *join_args(char **args, const char *sep);
int starts_with(const char *s, const char *prefix);
void tilde_path(const char *path, char *out, size_t n);  /* /Users/x/foo -> ~/foo */
int write_all(int fd, const char *s, size_t n);

#endif
