#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>

#include "../include/complete.h"
#include "../include/builtins.h"
#include "../include/plugin.h"
#include "../include/shell.h"
#include "../include/util.h"

extern char **environ;

void collect_commands(const char *prefix, strvec_t *out)
{
    size_t pl = strlen(prefix);

    for (int i = 0; builtin_table[i].name; i++)
        if (!strncmp(builtin_table[i].name, prefix, pl))
            sv_pushdup(out, builtin_table[i].name);
    for (int i = 0; i < alias_count(); i++)
        if (!strncmp(alias_name(i), prefix, pl))
            sv_pushdup(out, alias_name(i));
    for (int i = 0; i < func_count(); i++)
        if (!strncmp(func_name(i), prefix, pl))
            sv_pushdup(out, func_name(i));
    for (int i = 0; i < plugin_cmd_count(); i++)
        if (!strncmp(plugin_cmd_name(i), prefix, pl))
            sv_pushdup(out, plugin_cmd_name(i));

    const char *path = getenv("PATH");
    if (!path)
        return;
    char *dup = xstrdup(path);
    char *save = NULL;
    for (char *dir = strtok_r(dup, ":", &save); dir; dir = strtok_r(NULL, ":", &save))
    {
        DIR *d = opendir(dir);
        if (!d)
            continue;
        struct dirent *e;
        while ((e = readdir(d)))
        {
            if (e->d_name[0] == '.' || strncmp(e->d_name, prefix, pl) != 0)
                continue;
            char full[PATH_MAX];
            snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);
            struct stat st;
            if (stat(full, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111))
                sv_pushdup(out, e->d_name);
        }
        closedir(d);
    }
    free(dup);
}

void collect_files(const char *word, int dirs_only, strvec_t *out)
{
    const char *slash = strrchr(word, '/');
    char *dirpart = slash ? xstrndup(word, (size_t)(slash - word + 1)) : xstrdup("");
    const char *base = slash ? slash + 1 : word;

    sbuf_t real;
    sb_init(&real);
    if (!slash)
        sb_puts(&real, ".");
    else if (dirpart[0] == '~' && (dirpart[1] == '/' || dirpart[1] == '\0'))
    {
        sb_puts(&real, home_dir());
        sb_puts(&real, dirpart + 1);
    }
    else
        sb_puts(&real, dirpart);

    DIR *d = opendir(real.s);
    if (d)
    {
        size_t bl = strlen(base);
        struct dirent *e;
        while ((e = readdir(d)))
        {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            if (e->d_name[0] == '.' && base[0] != '.')
                continue;
            if (strncmp(e->d_name, base, bl) != 0)
                continue;

            char full[PATH_MAX];
            snprintf(full, sizeof(full), "%s/%s", real.s, e->d_name);
            struct stat st;
            int isdir = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
            if (dirs_only && !isdir)
                continue;

            sbuf_t c;
            sb_init(&c);
            sb_puts(&c, dirpart);
            sb_puts(&c, e->d_name);
            if (isdir)
                sb_putc(&c, '/');
            sv_push(out, sb_steal(&c));
        }
        closedir(d);
    }
    sb_free(&real);
    free(dirpart);
}

void collect_vars(const char *prefix, strvec_t *out)
{
    size_t pl = strlen(prefix);
    for (char **e = environ; *e; e++)
    {
        const char *eq = strchr(*e, '=');
        if (!eq || (size_t)(eq - *e) < pl || strncmp(*e, prefix, pl) != 0)
            continue;
        sbuf_t b;
        sb_init(&b);
        sb_putc(&b, '$');
        sb_putn(&b, *e, (size_t)(eq - *e));
        sv_push(out, sb_steal(&b));
    }
}

int command_exists(const char *name)
{
    static char last_name[256];
    static char last_path[64];
    static int last_result;

    if (!name || !*name)
        return 0;
    if (alias_get(name) || func_get(name) ||
        find_builtin(name) || find_plugin_cmd(name))
        return 1;

    const char *path = getenv("PATH");
    if (strlen(name) < sizeof(last_name) && !strcmp(name, last_name) &&
        !strncmp(path ? path : "", last_path, sizeof(last_path) - 1))
        return last_result;

    int r;
    struct stat st;
    if (strchr(name, '/'))
        r = stat(name, &st) == 0 && (S_ISDIR(st.st_mode) || (st.st_mode & 0111));
    else
    {
        char *f = find_in_path(name);
        r = f != NULL;
        free(f);
        if (!r && OPT(OPT_AUTOCD) && stat(name, &st) == 0 && S_ISDIR(st.st_mode))
            r = 1;
    }

    snprintf(last_name, sizeof(last_name), "%s", name);
    snprintf(last_path, sizeof(last_path), "%s", path ? path : "");
    last_result = r;
    return r;
}

static int edit_distance(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la > 64 || lb > 64)
        return 99;
    int rows[3][65];
    int *pp = rows[0], *prev = rows[1], *cur = rows[2];
    for (size_t j = 0; j <= lb; j++)
        prev[j] = (int)j;
    for (size_t i = 1; i <= la; i++)
    {
        cur[0] = (int)i;
        for (size_t j = 1; j <= lb; j++)
        {
            int cost = a[i - 1] == b[j - 1] ? 0 : 1;
            int v = prev[j] + 1;
            if (cur[j - 1] + 1 < v) v = cur[j - 1] + 1;
            if (prev[j - 1] + cost < v) v = prev[j - 1] + cost;
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && pp[j - 2] + 1 < v)
                v = pp[j - 2] + 1;
            cur[j] = v;
        }
        int *t = pp;
        pp = prev;
        prev = cur;
        cur = t;
    }
    return prev[lb];
}

char *suggest_command(const char *name)
{
    size_t nl = strlen(name);
    if (nl < 2 || nl > 64)
        return NULL;

    strvec_t all;
    sv_init(&all);
    collect_commands("", &all);

    int maxd = nl <= 3 ? 1 : 2;
    int best = maxd + 1;
    const char *bestc = NULL;
    for (int i = 0; i < all.n; i++)
    {
        size_t cl = strlen(all.v[i]);
        if (cl + (size_t)maxd < nl || nl + (size_t)maxd < cl)
            continue;
        int d = edit_distance(name, all.v[i]);
        if (d < best)
        {
            best = d;
            bestc = all.v[i];
        }
    }
    char *r = bestc ? xstrdup(bestc) : NULL;
    sv_free(&all);
    return r;
}
