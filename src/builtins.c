#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <termios.h>

#include "../include/builtins.h"
#include "../include/color.h"
#include "../include/input.h"
#include "../include/jobs.h"
#include "../include/plugin.h"
#include "../include/prompt.h"
#include "../include/shell.h"
#include "../include/util.h"
#include "../include/version.h"

extern char **environ;

/* ------------------------------------------------------------------ */
/* image                                                              */
/* ------------------------------------------------------------------ */

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64encode(const unsigned char *data, size_t len, FILE *out)
{
    size_t i = 0;
    while (i < len)
    {
        unsigned a = data[i++];
        int pad = 0;
        unsigned b = i < len ? data[i++] : (pad++, 0);
        unsigned c = i < len ? data[i++] : (pad++, 0);
        unsigned triple = (a << 16) | (b << 8) | c;
        putc(b64[(triple >> 18) & 0x3f], out);
        putc(b64[(triple >> 12) & 0x3f], out);
        putc(pad > 1 ? '=' : b64[(triple >> 6) & 0x3f], out);
        putc(pad > 0 ? '=' : b64[triple & 0x3f], out);
    }
}

static int imgcat(const char *path)
{
    struct stat st;
    FILE *f = NULL;
    if (stat(path, &st) < 0 || !(f = fopen(path, "rb")))
    {
        fprintf(stderr, "tsh image: %s: %s\n", path, strerror(errno));
        return 1;
    }
    unsigned char *buf = xmalloc((size_t)st.st_size);
    if (fread(buf, 1, (size_t)st.st_size, f) != (size_t)st.st_size)
    {
        free(buf);
        fclose(f);
        fprintf(stderr, "tsh image: read error\n");
        return 1;
    }
    fclose(f);
    printf("\033]1337;File=inline=1:");
    b64encode(buf, (size_t)st.st_size, stdout);
    printf("\a\n");
    free(buf);
    return 0;
}

/* ------------------------------------------------------------------ */
/* directories                                                        */
/* ------------------------------------------------------------------ */

static strvec_t dirstack;

static int do_chdir(const char *target, int print)
{
    char old[PATH_MAX];
    int have_old = getcwd(old, sizeof(old)) != NULL;

    if (chdir(target) != 0)
    {
        int err = errno;
        int ok = 0;
        const char *cdpath = getenv("CDPATH");
        if (cdpath && target[0] != '/' && strncmp(target, "./", 2) && strncmp(target, "../", 3) &&
            strcmp(target, ".") && strcmp(target, ".."))
        {
            char *dup = xstrdup(cdpath);
            char *save = NULL;
            for (char *d = strtok_r(dup, ":", &save); d; d = strtok_r(NULL, ":", &save))
            {
                char buf[PATH_MAX];
                snprintf(buf, sizeof(buf), "%s/%s", *d ? d : ".", target);
                if (chdir(buf) == 0)
                {
                    ok = 1;
                    print = 1;
                    break;
                }
            }
            free(dup);
        }
        if (!ok)
        {
            fprintf(stderr, "%scd: %s: %s%s\n", color_spec_fd(2, "red"), target, strerror(err), c_reset_fd(2));
            return 1;
        }
    }

    char now[PATH_MAX];
    if (getcwd(now, sizeof(now)))
    {
        setenv("PWD", now, 1);
        if (print)
            printf("%s\n", now);
    }
    if (have_old)
        setenv("OLDPWD", old, 1);
    if (OPT(OPT_TITLE))
    {
        char t[PATH_MAX];
        tilde_path(now, t, sizeof(t));
        fprintf(stderr, "\033]0;%s\007", t);
    }
    run_hook("chpwd", NULL);
    return 0;
}

int builtin_cd(char **args)
{
    const char *t = args[1];
    if (!t || !strcmp(t, "~"))
        return do_chdir(home_dir(), 0);
    if (!strcmp(t, "-"))
    {
        const char *old = getenv("OLDPWD");
        if (!old)
        {
            fprintf(stderr, "cd: OLDPWD not set\n");
            return 1;
        }
        char *c = xstrdup(old);
        int r = do_chdir(c, 1);
        free(c);
        return r;
    }
    return do_chdir(t, 0);
}

static void print_dirs(void)
{
    char cwd[PATH_MAX], t[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd)))
        snprintf(cwd, sizeof(cwd), "?");
    tilde_path(cwd, t, sizeof(t));
    printf("%s", t);
    for (int i = dirstack.n - 1; i >= 0; i--)
    {
        tilde_path(dirstack.v[i], t, sizeof(t));
        printf(" %s", t);
    }
    printf("\n");
}

static int builtin_pushd(char **args)
{
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd)))
    {
        perror("pushd");
        return 1;
    }
    if (!args[1])
    {
        if (dirstack.n == 0)
        {
            fprintf(stderr, "pushd: no other directory\n");
            return 1;
        }
        char *top = xstrdup(dirstack.v[dirstack.n - 1]);
        if (do_chdir(top, 0))
        {
            free(top);
            return 1;
        }
        free(dirstack.v[dirstack.n - 1]);
        dirstack.v[dirstack.n - 1] = xstrdup(cwd);
        free(top);
        print_dirs();
        return 0;
    }
    if (do_chdir(args[1], 0))
        return 1;
    sv_pushdup(&dirstack, cwd);
    print_dirs();
    return 0;
}

static int builtin_popd(char **args)
{
    (void)args;
    if (dirstack.n == 0)
    {
        fprintf(stderr, "popd: directory stack empty\n");
        return 1;
    }
    char *top = dirstack.v[--dirstack.n];
    int r = do_chdir(top, 0);
    free(top);
    if (!r)
        print_dirs();
    return r;
}

static int builtin_dirs(char **args)
{
    if (args[1] && !strcmp(args[1], "-c"))
    {
        sv_free(&dirstack);
        return 0;
    }
    print_dirs();
    return 0;
}

static int builtin_pwd(char **args)
{
    (void)args;
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd)))
    {
        perror("pwd");
        return 1;
    }
    printf("%s\n", cwd);
    return 0;
}

/* ------------------------------------------------------------------ */
/* simple builtins                                                    */
/* ------------------------------------------------------------------ */

static int builtin_clear(char **args)
{
    (void)args;
    printf("\033[H\033[2J\033[3J");
    return 0;
}

static int builtin_true(char **args) { (void)args; return 0; }
static int builtin_false(char **args) { (void)args; return 1; }

static int builtin_echo(char **args)
{
    int newline = 1, esc = 0, i = 1;
    for (; args[i] && args[i][0] == '-' && args[i][1]; i++)
    {
        const char *f = args[i] + 1;
        if (strspn(f, "neE") != strlen(f))
            break;
        for (; *f; f++)
        {
            if (*f == 'n') newline = 0;
            else if (*f == 'e') esc = 1;
            else esc = 0;
        }
    }

    for (int first = 1; args[i]; i++, first = 0)
    {
        if (!first)
            putchar(' ');
        if (!esc)
        {
            fputs(args[i], stdout);
            continue;
        }
        for (const char *p = args[i]; *p; p++)
        {
            if (*p != '\\' || !p[1])
            {
                putchar(*p);
                continue;
            }
            p++;
            switch (*p)
            {
                case 'n': putchar('\n'); break;
                case 't': putchar('\t'); break;
                case 'r': putchar('\r'); break;
                case 'a': putchar('\a'); break;
                case 'b': putchar('\b'); break;
                case 'e': putchar(27); break;
                case '\\': putchar('\\'); break;
                case 'c': fflush(stdout); return 0;
                case '0':
                {
                    int v = 0;
                    for (int k = 0; k < 3 && p[1] >= '0' && p[1] <= '7'; k++)
                        v = v * 8 + (*++p - '0');
                    putchar(v);
                    break;
                }
                default:
                    putchar('\\');
                    putchar(*p);
            }
        }
    }
    if (newline)
        putchar('\n');
    return 0;
}

static int builtin_exit(char **args)
{
    static int warned = 0;
    if (sh.interactive && jobs_stopped() && !warned)
    {
        fprintf(stderr, "tinyshell: there are stopped jobs (run `exit` again to quit anyway)\n");
        warned = 1;
        return 1;
    }
    int code = args[1] ? atoi(args[1]) : sh.last_status;
    fflush(stdout);
    exit(code);
}

static int cmp_env(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int builtin_export(char **args)
{
    if (!args[1] || !strcmp(args[1], "-p"))
    {
        int n = 0;
        while (environ[n])
            n++;
        char **copy = xmalloc((size_t)(n + 1) * sizeof(char *));
        memcpy(copy, environ, (size_t)n * sizeof(char *));
        qsort(copy, (size_t)n, sizeof(char *), cmp_env);
        for (int i = 0; i < n; i++)
        {
            const char *eq = strchr(copy[i], '=');
            if (!eq)
                continue;
            printf("%s%.*s%s=%s\n", color_spec("cyan"), (int)(eq - copy[i]), copy[i], c_reset(), eq + 1);
        }
        free(copy);
        return 0;
    }

    int st = 0;
    for (int i = 1; args[i]; i++)
    {
        char *eq = strchr(args[i], '=');
        size_t nl = eq ? (size_t)(eq - args[i]) : strlen(args[i]);
        if (!is_valid_name(args[i], nl))
        {
            fprintf(stderr, "export: `%s': not a valid identifier\n", args[i]);
            st = 1;
            continue;
        }
        if (eq)
        {
            char *name = xstrndup(args[i], nl);
            setenv(name, eq + 1, 1);
            free(name);
        }
    }
    return st;
}

static int builtin_unset(char **args)
{
    int funcs = 0;
    for (int i = 1; args[i]; i++)
    {
        if (!strcmp(args[i], "-f")) { funcs = 1; continue; }
        if (!strcmp(args[i], "-v")) { funcs = 0; continue; }
        if (funcs)
            func_unset(args[i]);
        else
            unsetenv(args[i]);
    }
    return 0;
}

static void print_squoted(const char *s)
{
    putchar('\'');
    for (; *s; s++)
    {
        if (*s == '\'')
            fputs("'\\''", stdout);
        else
            putchar(*s);
    }
    putchar('\'');
}

static int builtin_alias(char **args)
{
    if (!args[1])
    {
        for (int i = 0; i < alias_count(); i++)
        {
            printf("alias %s%s%s=", color_spec("bold"), alias_name(i), c_reset());
            print_squoted(alias_value(i));
            putchar('\n');
        }
        return 0;
    }

    int st = 0;
    for (int i = 1; args[i]; i++)
    {
        char *eq = strchr(args[i], '=');
        if (eq)
        {
            if (eq == args[i])
            {
                fprintf(stderr, "alias: `%s': invalid alias name\n", args[i]);
                st = 1;
                continue;
            }
            char *name = xstrndup(args[i], (size_t)(eq - args[i]));
            alias_set(name, eq + 1);
            free(name);
        }
        else
        {
            const char *v = alias_get(args[i]);
            if (!v)
            {
                fprintf(stderr, "alias: %s: not found\n", args[i]);
                st = 1;
                continue;
            }
            printf("alias %s=", args[i]);
            print_squoted(v);
            putchar('\n');
        }
    }
    return st;
}

static int builtin_unalias(char **args)
{
    if (!args[1])
    {
        fprintf(stderr, "usage: unalias [-a] name ...\n");
        return 2;
    }
    int st = 0;
    for (int i = 1; args[i]; i++)
    {
        if (!strcmp(args[i], "-a"))
            alias_clear();
        else if (alias_unset(args[i]) < 0)
        {
            fprintf(stderr, "unalias: %s: not found\n", args[i]);
            st = 1;
        }
    }
    return st;
}

static int valid_func_name(const char *s)
{
    if (!*s || isdigit((unsigned char)*s))
        return 0;
    for (; *s; s++)
        if (!(isalnum((unsigned char)*s) || strchr("_-.:+@", *s)))
            return 0;
    return 1;
}

static void print_function(const char *name, const char *body)
{
    printf("function %s%s%s ", color_spec("bold"), name, c_reset());
    print_squoted(body);
    putchar('\n');
}

static int builtin_function(char **args)
{
    if (!args[1])
    {
        for (int i = 0; i < func_count(); i++)
            print_function(func_name(i), func_get(func_name(i)));
        return 0;
    }
    if (!args[2])
    {
        const char *b = func_get(args[1]);
        if (!b)
        {
            fprintf(stderr, "function: %s: not defined\n", args[1]);
            return 1;
        }
        print_function(args[1], b);
        return 0;
    }
    if (!valid_func_name(args[1]))
    {
        fprintf(stderr, "function: `%s': invalid name\n", args[1]);
        return 1;
    }
    char *body = join_args(args + 2, " ");
    func_set(args[1], body);
    free(body);
    return 0;
}

static int builtin_unfunction(char **args)
{
    int st = 0;
    for (int i = 1; args[i]; i++)
        if (func_unset(args[i]) < 0)
        {
            fprintf(stderr, "unfunction: %s: not defined\n", args[i]);
            st = 1;
        }
    return st;
}

static int builtin_return(char **args)
{
    if (sh.func_depth == 0)
    {
        fprintf(stderr, "return: can only be used in a function\n");
        return 1;
    }
    int n = args[1] ? atoi(args[1]) : sh.last_status;
    sh.func_return = 1;
    sh.last_status = n;
    return n;
}

static int builtin_source(char **args)
{
    if (!args[1])
    {
        fprintf(stderr, "usage: source FILE [args...]\n");
        return 2;
    }
    return run_file(args[1], args[2] ? args + 1 : NULL);
}

static int builtin_eval(char **args)
{
    char *s = join_args(args + 1, " ");
    int st = run_line(s);
    free(s);
    return st;
}

static int builtin_exec(char **args)
{
    if (!args[1])
        return 0;
    if (sh.have_tmodes)
        tcsetattr(STDIN_FILENO, TCSADRAIN, &sh.tmodes);
    fflush(stdout);
    fflush(stderr);
    execvp(args[1], args + 1);
    fprintf(stderr, "exec: %s: %s\n", args[1], strerror(errno));
    return 127;
}

static int builtin_builtin(char **args)
{
    if (!args[1])
        return 0;
    builtin_fn f = find_builtin(args[1]);
    if (!f)
    {
        fprintf(stderr, "builtin: %s: not a shell builtin\n", args[1]);
        return 1;
    }
    return f(args + 1);
}

static int builtin_type(char **args)
{
    int st = 0, path_only = 0, i = 1;
    if (args[1] && !strcmp(args[1], "-p"))
    {
        path_only = 1;
        i = 2;
    }
    for (; args[i]; i++)
    {
        const char *n = args[i];
        const char *v;
        char *p;
        if (!path_only && (v = alias_get(n)))
            printf("%s is aliased to `%s'\n", n, v);
        else if (!path_only && func_get(n))
            printf("%s is a function\n", n);
        else if (!path_only && find_builtin(n))
            printf("%s is a shell builtin\n", n);
        else if (!path_only && find_plugin_cmd(n))
            printf("%s is a plugin command\n", n);
        else if ((p = find_in_path(n)))
        {
            printf(path_only ? "%s%s\n" : "%s is %s\n", path_only ? "" : n, p);
            free(p);
        }
        else
        {
            fprintf(stderr, "type: %s: not found\n", n);
            st = 1;
        }
    }
    return st;
}

static int builtin_history(char **args)
{
    if (args[1] && !strcmp(args[1], "-c"))
    {
        history_clear();
        return 0;
    }
    int n = history_len();
    int start = 0;
    if (args[1])
    {
        int k = atoi(args[1]);
        if (k > 0 && k < n)
            start = n - k;
    }
    for (int i = start; i < n; i++)
        printf("%s%5d%s  %s\n", color_spec("dim"), i + 1, c_reset(), history_at(i));
    return 0;
}

static int builtin_read(char **args)
{
    int raw = 0, i = 1;
    const char *prompt = NULL;
    for (; args[i] && args[i][0] == '-'; i++)
    {
        if (!strcmp(args[i], "-r"))
            raw = 1;
        else if (!strcmp(args[i], "-p") && args[i + 1])
            prompt = args[++i];
        else
            break;
    }
    if (prompt)
    {
        fputs(prompt, stderr);
        fflush(stderr);
    }

    sbuf_t line;
    sb_init(&line);
    sb_puts(&line, "");
    char c;
    int got = 0;
    ssize_t r;
    while ((r = read(STDIN_FILENO, &c, 1)) != 0)
    {
        if (r < 0)
        {
            if (errno == EINTR && !sh_got_sigint)
                continue;
            sh_got_sigint = 0;
            sb_free(&line);
            return 130;
        }
        got = 1;
        if (c == '\n')
            break;
        if (!raw && c == '\\')
        {
            if (read(STDIN_FILENO, &c, 1) == 1 && c != '\n')
                sb_putc(&line, c);
            continue;
        }
        sb_putc(&line, c);
    }
    if (!got)
    {
        sb_free(&line);
        return 1;
    }

    char *defvars[] = {"REPLY", NULL};
    char **vars = args[i] ? args + i : defvars;
    const char *p = line.s;
    for (int v = 0; vars[v]; v++)
    {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!vars[v + 1])
        {
            size_t n = strlen(p);
            while (n && (p[n - 1] == ' ' || p[n - 1] == '\t'))
                n--;
            char *val = xstrndup(p, n);
            setenv(vars[v], val, 1);
            free(val);
            break;
        }
        const char *e = p;
        while (*e && *e != ' ' && *e != '\t')
            e++;
        char *val = xstrndup(p, (size_t)(e - p));
        setenv(vars[v], val, 1);
        free(val);
        p = e;
    }
    sb_free(&line);
    return 0;
}

static void list_options(void)
{
    for (int i = 0; i < OPT_COUNT; i++)
        printf("  %-16s %s%-3s%s  %s%s%s\n", shopts[i].name,
               color_spec(shopts[i].value ? "bold green" : "dim"), shopts[i].value ? "on" : "off",
               c_reset(), color_spec("dim"), shopts[i].desc, c_reset());
}

static int parse_onoff(const char *s)
{
    if (!strcasecmp(s, "on") || !strcasecmp(s, "true") || !strcmp(s, "1") || !strcasecmp(s, "yes"))
        return 1;
    if (!strcasecmp(s, "off") || !strcasecmp(s, "false") || !strcmp(s, "0") || !strcasecmp(s, "no"))
        return 0;
    return -1;
}

static int builtin_set(char **args)
{
    if (!args[1])
    {
        list_options();
        return 0;
    }

    int st = 0;
    for (int i = 1; args[i]; i++)
    {
        const char *a = args[i];
        if (!strcmp(a, "--"))
        {
            /* set -- a b c: replace the positional parameters */
            static char **owned = NULL;
            strvec_t v;
            sv_init(&v);
            sv_pushdup(&v, sh.npos ? sh.pos[0] : "tinyshell");
            for (int k = i + 1; args[k]; k++)
                sv_pushdup(&v, args[k]);
            char **old = owned;
            int n = v.n;
            owned = sv_finish(&v);
            sh.pos = owned;
            sh.npos = n;
            free_argv(old);
            return st;
        }
        if (!strcmp(a, "-o") || !strcmp(a, "+o"))
        {
            int on = a[0] == '-';
            if (!args[i + 1])
            {
                list_options();
                continue;
            }
            int o = opt_find(args[++i]);
            if (o < 0)
            {
                fprintf(stderr, "set: %s: unknown option (see `set`)\n", args[i]);
                st = 1;
                continue;
            }
            shopts[o].value = on;
            continue;
        }
        if ((a[0] == '-' || a[0] == '+') && a[1])
        {
            int on = a[0] == '-';
            for (const char *q = a + 1; *q; q++)
            {
                if (*q == 'e') shopts[OPT_ERREXIT].value = on;
                else if (*q == 'x') shopts[OPT_XTRACE].value = on;
                else if (*q == 'C') shopts[OPT_NOCLOBBER].value = on;
                else
                {
                    fprintf(stderr, "set: -%c: unknown flag\n", *q);
                    st = 1;
                }
            }
            continue;
        }
        int o = opt_find(a);
        int v = args[i + 1] ? parse_onoff(args[i + 1]) : -1;
        if (o >= 0 && v >= 0)
        {
            shopts[o].value = v;
            i++;
            continue;
        }
        fprintf(stderr, "set: usage: set [-o|+o option] [-e|-x|-C] | set option on|off\n");
        st = 2;
    }
    return st;
}

/* ------------------------------------------------------------------ */
/* tsh                                                                */
/* ------------------------------------------------------------------ */

static int version_compare(const char *a, const char *b)
{
    if (*a == 'v') a++;
    if (*b == 'v') b++;
    int a1 = 0, a2 = 0, a3 = 0, b1 = 0, b2 = 0, b3 = 0;
    if (sscanf(a, "%d.%d.%d", &a1, &a2, &a3) < 2) return 0;
    if (sscanf(b, "%d.%d.%d", &b1, &b2, &b3) < 2) return 0;
    if (a1 != b1) return a1 > b1 ? 1 : -1;
    if (a2 != b2) return a2 > b2 ? 1 : -1;
    if (a3 != b3) return a3 > b3 ? 1 : -1;
    return 0;
}

static int check_update(void)
{
    char cmd[512];
    snprintf(cmd, sizeof(cmd),
             "curl -sL --connect-timeout 5 \"https://api.github.com/repos/%s/releases/latest\"",
             TINYSHELL_REPO);
    FILE *f = popen(cmd, "r");
    if (!f)
    {
        printf("Could not check for updates (curl failed).\n");
        return 1;
    }

    char line[1024], tag[64] = {0};
    int is_error = 0;
    while (fgets(line, sizeof(line), f))
    {
        if (strstr(line, "\"message\""))
            is_error = 1;
        char *p = strstr(line, "\"tag_name\"");
        if (!p || !(p = strchr(p, ':')))
            continue;
        while (*p && *p != '"') p++;
        if (!*p) continue;
        p++;
        char *end = strchr(p, '"');
        if (!end) continue;
        *end = '\0';
        snprintf(tag, sizeof(tag), "%s", p);
        break;
    }
    int status = pclose(f);

    if (!tag[0])
    {
        if (status != 0) printf("Could not check for updates (network error).\n");
        else if (is_error) printf("No releases found on GitHub.\n");
        else printf("Could not parse latest release info.\n");
        return 1;
    }

    int cmp = version_compare(tag, TINYSHELL_VERSION_TAG);
    if (cmp > 0)
    {
        printf("Update available: %s (current: %s)\n", tag, TINYSHELL_VERSION_TAG);
        printf("  https://github.com/%s/releases/tag/%s\n", TINYSHELL_REPO, tag);
    }
    else if (cmp < 0)
        printf("Current version (%s) is newer than latest release (%s).\n", TINYSHELL_VERSION_TAG, tag);
    else
        printf("TinyShell is up to date (%s).\n", TINYSHELL_VERSION_TAG);
    return 0;
}

/* Replace (or add) `export VAR=value` in the rc file. */
static int save_rc_setting(const char *var, const char *value)
{
    char *path = rc_path();
    sbuf_t out;
    sb_init(&out);
    sb_puts(&out, "");

    char prefix[128], other[128];
    snprintf(prefix, sizeof(prefix), "export %s=", var);
    snprintf(other, sizeof(other), "export TSH_PROMPT=");

    FILE *f = fopen(path, "r");
    if (f)
    {
        char *line = NULL;
        size_t cap = 0;
        while (getline(&line, &cap, f) > 0)
        {
            const char *l = line;
            while (*l == ' ' || *l == '\t') l++;
            if (starts_with(l, prefix))
                continue;
            if (!strcmp(var, "TSH_THEME") && starts_with(l, other))
                sb_puts(&out, "# ");
            sb_puts(&out, line);
        }
        free(line);
        fclose(f);
        if (out.len && out.s[out.len - 1] != '\n')
            sb_putc(&out, '\n');
    }
    sb_printf(&out, "%s%s\n", prefix, value);

    f = fopen(path, "w");
    if (!f)
    {
        fprintf(stderr, "tsh: %s: %s\n", path, strerror(errno));
        free(path);
        sb_free(&out);
        return 1;
    }
    fputs(out.s, f);
    fclose(f);
    printf("  saved to %s\n", path);
    free(path);
    sb_free(&out);
    return 0;
}

static void print_indented(const char *s, const char *indent)
{
    fputs(indent, stdout);
    for (; *s; s++)
    {
        putchar(*s);
        if (*s == '\n' && s[1])
            fputs(indent, stdout);
    }
}

static int tsh_theme(char **args)
{
    if (!args[2] || !strcmp(args[2], "list"))
    {
        const char *custom = getenv("TSH_PROMPT");
        const char *cur = getenv("TSH_THEME");
        if (!theme_find(cur))
            cur = "default";
        printf("%sThemes%s (preview with your current directory)\n\n", color_spec("bold"), c_reset());
        for (int i = 0; i < theme_count(); i++)
        {
            const theme_t *t = theme_at(i);
            int active = !(custom && *custom) && !strcmp(t->name, cur);
            printf("  %s%s %-8s%s %s%s%s\n", color_spec(active ? "bold green" : "bold"),
                   active ? "\xe2\x97\x8f" : " ", t->name, c_reset(), color_spec("dim"), t->desc, c_reset());
            char *r = prompt_render(t->fmt);
            const char *body = r;
            while (*body == '\n') body++;
            print_indented(body, "      ");
            printf("%s\n\n", c_reset());
            free(r);
        }
        if (custom && *custom)
            printf("  (TSH_PROMPT is set, so it overrides the theme)\n\n");
        printf("Use %stsh theme NAME%s to switch, add %s--save%s to keep it.\n",
               color_spec("bold"), c_reset(), color_spec("bold"), c_reset());
        return 0;
    }

    const theme_t *t = theme_find(args[2]);
    if (!t)
    {
        fprintf(stderr, "tsh theme: unknown theme '%s' (see: tsh theme)\n", args[2]);
        return 1;
    }
    setenv("TSH_THEME", t->name, 1);
    unsetenv("TSH_PROMPT");
    if (args[3] && !strcmp(args[3], "--save"))
        return save_rc_setting("TSH_THEME", t->name);
    printf("  theme set to %s for this session (add --save to keep it)\n", t->name);
    return 0;
}

static int tsh_colors(void)
{
    static const char *names[] = {"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white", NULL};
    printf("%sNamed colors%s\n  ", color_spec("bold"), c_reset());
    for (int i = 0; names[i]; i++)
        printf("%s%s%s ", color_spec(names[i]), names[i], c_reset());
    printf("\n  ");
    for (int i = 0; names[i]; i++)
    {
        char s[32];
        snprintf(s, sizeof(s), "bright-%s", names[i]);
        printf("%s%s%s ", color_spec(s), s, c_reset());
    }
    printf("\n\n%sStyles%s\n  %sbold%s %sdim%s %sitalic%s %sunderline%s %sreverse%s\n",
           color_spec("bold"), c_reset(), color_spec("bold"), c_reset(), color_spec("dim"), c_reset(),
           color_spec("italic"), c_reset(), color_spec("underline"), c_reset(), color_spec("reverse"), c_reset());
    printf("\n%s256 colors%s (use the number)\n", color_spec("bold"), c_reset());
    for (int i = 0; i < 256; i++)
    {
        char s[16];
        snprintf(s, sizeof(s), "bg:%d", i);
        printf("%s %3d %s", color_spec(s), i, c_reset());
        if (i == 15 || (i > 15 && (i - 15) % 12 == 0))
            putchar('\n');
    }
    printf("\nAlso: #rrggbb, bg:COLOR, combinations like \"bold #ff8800 bg:236\"\n\n");

    static const struct { const char *var, *dflt, *what; } vars[] = {
        {"TSH_COLOR_CMD", "bold green", "valid command"},
        {"TSH_COLOR_ERR", "bold red", "unknown command"},
        {"TSH_COLOR_STR", "yellow", "quoted strings"},
        {"TSH_COLOR_VAR", "cyan", "$variables"},
        {"TSH_COLOR_OP", "magenta", "| && ; > operators"},
        {"TSH_COLOR_COMMENT", "dim", "# comments"},
        {"TSH_COLOR_SUGGEST", "dim", "autosuggestions"},
        {"TSH_COLOR_PROMPT_OK", "bold green", "{status} after success"},
        {"TSH_COLOR_PROMPT_ERR", "bold red", "{status} after failure"},
        {NULL, NULL, NULL}};
    printf("%sHighlight colors%s (export these to change them)\n", color_spec("bold"), c_reset());
    for (int i = 0; vars[i].var; i++)
    {
        const char *v = getenv(vars[i].var);
        printf("  %-22s %s%-16s%s %s\n", vars[i].var, color_env(vars[i].var, vars[i].dflt),
               v && *v ? v : vars[i].dflt, c_reset(), vars[i].what);
    }
    return 0;
}

static const char rc_template[] =
    "# ~/.tinyshellrc — run `tsh reload` after editing\n"
    "\n"
    "# Prompt: pick a theme (see `tsh theme`) or write your own (see `help prompt`)\n"
    "# export TSH_THEME=default\n"
    "# export TSH_PROMPT='{bold blue}\\w{reset}\\( {magenta}\\g{reset}\\) {status}>{reset} '\n"
    "\n"
    "# Aliases\n"
    "alias ll='ls -lah'\n"
    "alias ..='cd ..'\n"
    "\n"
    "# Functions ($1, $2, \"$@\" are the arguments)\n"
    "function mkcd 'mkdir -p \"$1\" && cd \"$1\"'\n"
    "\n"
    "# Options (see `set`)\n"
    "# set autosuggest on\n";

static int tsh_config(void)
{
    char *path = rc_path();
    struct stat st;
    if (stat(path, &st) != 0)
    {
        FILE *f = fopen(path, "w");
        if (f)
        {
            fputs(rc_template, f);
            fclose(f);
            printf("  created %s\n", path);
        }
    }
    const char *ed = getenv("VISUAL");
    if (!ed || !*ed)
        ed = getenv("EDITOR");
    if (!ed || !*ed)
        ed = "vi";
    sbuf_t cmd;
    sb_init(&cmd);
    sb_printf(&cmd, "%s '%s'", ed, path);
    int r = run_line(cmd.s);
    sb_free(&cmd);
    if (r == 0)
    {
        run_file(path, NULL);
        printf("  reloaded %s\n", path);
    }
    free(path);
    return r;
}

static void tsh_usage(void)
{
    const char *b = color_spec("bold"), *r = c_reset();
    printf("%sUsage:%s tsh <command>\n\n", b, r);
    printf("  version                    Show version\n");
    printf("  update                     Check GitHub for a newer release\n");
    printf("  theme [NAME [--save]]      List / preview / switch prompt themes\n");
    printf("  colors                     Show colors you can use in themes and highlighting\n");
    printf("  config                     Edit ~/.tinyshellrc (then reload it)\n");
    printf("  reload                     Re-run ~/.tinyshellrc\n");
    printf("  history                    Show command history\n");
    printf("  image <file>               Display an image (iTerm2 / WezTerm / VS Code)\n");
    printf("  plugin [list|load <path>]  Plugin management\n");
    printf("  help                       This help\n");
}

static int builtin_tsh(char **args)
{
    const char *sub = args[1];
    if (!sub || !strcmp(sub, "-v") || !strcmp(sub, "--version") || !strcmp(sub, "version"))
    {
        printf("TinyShell %s\n", TINYSHELL_VERSION_TAG);
        return 0;
    }
    if (!strcmp(sub, "update") || !strcmp(sub, "check"))
        return check_update();
    if (!strcmp(sub, "history"))
        return builtin_history(args + 1);
    if (!strcmp(sub, "theme") || !strcmp(sub, "themes"))
        return tsh_theme(args);
    if (!strcmp(sub, "colors") || !strcmp(sub, "colours"))
        return tsh_colors();
    if (!strcmp(sub, "config"))
        return tsh_config();
    if (!strcmp(sub, "reload"))
    {
        char *path = rc_path();
        int r = run_file(path, NULL);
        free(path);
        return r;
    }
    if (!strcmp(sub, "image"))
    {
        if (!args[2])
        {
            fprintf(stderr, "usage: tsh image <file>\n");
            return 1;
        }
        return imgcat(args[2]);
    }
    if (!strcmp(sub, "plugin") || !strcmp(sub, "plugins"))
    {
        if (!args[2] || !strcmp(args[2], "list"))
        {
            list_plugins(stdout);
            return 0;
        }
        if (!strcmp(args[2], "load") && args[3])
        {
            if (load_plugin_cmd(args[3]) == 0)
            {
                printf("  plugin loaded\n");
                return 0;
            }
            fprintf(stderr, "  failed to load plugin: %s\n", args[3]);
            return 1;
        }
        fprintf(stderr, "usage: tsh plugin list | tsh plugin load <path>\n");
        return 1;
    }
    if (!strcmp(sub, "help") || !strcmp(sub, "-h") || !strcmp(sub, "--help"))
    {
        tsh_usage();
        return 0;
    }
    fprintf(stderr, "tsh: unknown command '%s' (see: tsh help)\n", sub);
    return 1;
}

/* ------------------------------------------------------------------ */
/* help                                                               */
/* ------------------------------------------------------------------ */

static void help_syntax(void)
{
    const char *b = color_spec("bold"), *r = c_reset();
    printf("%sCommand syntax%s\n", b, r);
    printf("  a | b              pipe                    a ; b         run in sequence\n");
    printf("  a && b             b only if a succeeds    a || b        b only if a fails\n");
    printf("  a &                run in background       ! a           invert exit status\n");
    printf("  time a             measure a command       # ...         comment\n");
    printf("\n%sRedirection%s\n", b, r);
    printf("  > f  >> f  < f     stdout / append / stdin\n");
    printf("  2> f  2>> f        stderr                  2>&1          stderr to stdout\n");
    printf("  &> f  &>> f        stdout and stderr       >| f          overwrite despite noclobber\n");
    printf("  <<< \"text\"         here-string             n>&-          close fd n\n");
    printf("\n%sExpansion%s\n", b, r);
    printf("  $VAR ${VAR}        variables               $(cmd)        command output\n");
    printf("  $((1 + 2 * x))     arithmetic              ~ ~/dir       home directory\n");
    printf("  * ? [abc]          globs                   \"...\" '...'   quoting, \\ escapes\n");
    printf("  ${VAR:-default}    default if unset/empty  ${VAR:=x}     assign default\n");
    printf("  ${VAR:+alt}        alt if set              ${#VAR}       length\n");
    printf("  ${VAR#pre} ${VAR%%suf}  strip prefix/suffix  (## %%%% = longest match)\n");
    printf("  $? $$ $! $# $@ $1  status, pid, last bg pid, arg count, args\n");
    printf("  !! !$ !* !n !-n !str   history expansion\n");
    printf("  FOO=bar cmd        set a variable for one command only\n");
    printf("\n%sCustomizing%s\n", b, r);
    printf("  alias ll='ls -la'                      function mkcd 'mkdir -p \"$1\" && cd \"$1\"'\n");
    printf("  Hook functions: precmd (before prompt), preexec (before a command, $1 = line),\n");
    printf("  chpwd (after cd), command_not_found_handler ($1 = the command)\n");
    printf("  More: help prompt, help keys, set, tsh theme, tsh colors\n");
}

static void help_keys(void)
{
    const char *b = color_spec("bold"), *r = c_reset();
    printf("%sLine editing%s\n", b, r);
    printf("  ← → / Ctrl+B Ctrl+F      move               Alt+← → / Alt+B Alt+F   move by word\n");
    printf("  Home End / Ctrl+A Ctrl+E start / end        → or Ctrl+F at end      accept suggestion\n");
    printf("  ↑ ↓ / Ctrl+P Ctrl+N      history (filtered by what you've typed)\n");
    printf("  Ctrl+R                   search history (Ctrl+R again for older, Enter runs it)\n");
    printf("  Tab                      complete commands, files, $VARS, options\n");
    printf("  Ctrl+W / Alt+Backspace   delete word        Alt+D                   delete next word\n");
    printf("  Ctrl+U / Ctrl+K          delete to start / end   Ctrl+Y            paste deleted text\n");
    printf("  Ctrl+T                   swap characters    Alt+.                   insert last argument\n");
    printf("  Ctrl+L                   clear screen       Ctrl+X Ctrl+E           edit in $EDITOR\n");
    printf("  Alt+Enter                insert a newline   Ctrl+C / Ctrl+D         cancel / exit\n");
    printf("  Ctrl+Z (while running)   suspend the job; resume with fg or bg\n");
}

static void help_prompt(void)
{
    const char *b = color_spec("bold"), *r = c_reset();
    printf("%sPrompt%s — set TSH_THEME (see `tsh theme`) or write TSH_PROMPT yourself:\n\n", b, r);
    printf("  \\u user   \\h host   \\H full host   \\w directory   \\W directory name\n");
    printf("  \\$ $ (# for root)   \\t time   \\T HH:MM   \\D date   \\? exit code   \\n newline\n");
    printf("  These are empty when they don't apply:\n");
    printf("  \\s exit code if it failed   \\g git branch   \\d last command's duration\n");
    printf("  \\j number of jobs           \\v python venv / conda env\n\n");
    printf("  \\( ... \\)   a group that disappears when a conditional inside it is empty\n");
    printf("  {color}    any color spec: {bold red} {#ff8800} {208} {bg:blue white} {reset}\n");
    printf("  {status}   green after success, red after failure\n\n");
    printf("  Example:\n");
    printf("    export TSH_PROMPT='{bold blue}\\w{reset}\\( on {magenta}\\g{reset}\\) {status}❯{reset} '\n\n");
    printf("  Other settings: TSH_PROMPT2 (continuation lines), TSH_PROMPT_DIRTRIM=3,\n");
    printf("  TSH_DURATION_MIN=2000 (ms before \\d shows). Colors: `tsh colors`.\n");
}

static int builtin_help(char **args)
{
    const char *b = color_spec("bold"), *g = color_spec("green"), *r = c_reset();

    if (args[1])
    {
        if (!strcmp(args[1], "keys")) { help_keys(); return 0; }
        if (!strcmp(args[1], "prompt")) { help_prompt(); return 0; }
        if (!strcmp(args[1], "syntax")) { help_syntax(); return 0; }
        for (int i = 0; builtin_table[i].name; i++)
            if (!strcmp(builtin_table[i].name, args[1]))
            {
                printf("%s%s%s %s\n    %s\n", g, builtin_table[i].name, r, builtin_table[i].usage,
                       builtin_table[i].desc);
                return 0;
            }
        fprintf(stderr, "help: no help for '%s' (try: help, help syntax, help keys, help prompt)\n", args[1]);
        return 1;
    }

    printf("%sTinyShell %s%s\n\n%sBuiltins%s\n", b, TINYSHELL_VERSION_TAG, r, b, r);
    for (int i = 0; builtin_table[i].name; i++)
    {
        printf("  %s%-10s%s %-24s %s\n", g, builtin_table[i].name, r, builtin_table[i].usage,
               builtin_table[i].desc);
    }
    printf("\nMore: %shelp syntax%s  %shelp keys%s  %shelp prompt%s  %stsh help%s  %sset%s (options)\n",
           b, r, b, r, b, r, b, r, b, r);
    return 0;
}

/* ------------------------------------------------------------------ */
/* table                                                              */
/* ------------------------------------------------------------------ */

const builtin_t builtin_table[] = {
    {"cd",         builtin_cd,         "[dir|-]",              "change directory (uses CDPATH)"},
    {"pwd",        builtin_pwd,        "",                     "print working directory"},
    {"pushd",      builtin_pushd,      "[dir]",                "push directory and cd into it"},
    {"popd",       builtin_popd,       "",                     "pop directory and cd back"},
    {"dirs",       builtin_dirs,       "[-c]",                 "show directory stack"},
    {"echo",       builtin_echo,       "[-neE] [text...]",     "print text (-e: interpret \\n \\t \\e)"},
    {"read",       builtin_read,       "[-r] [-p prompt] [var...]", "read a line into variables"},
    {"export",     builtin_export,     "[NAME=value...]",      "set/show environment variables"},
    {"unset",      builtin_unset,      "[-f] NAME...",         "remove variables (or functions with -f)"},
    {"alias",      builtin_alias,      "[name[=value]...]",    "define or show aliases"},
    {"unalias",    builtin_unalias,    "[-a] name...",         "remove aliases"},
    {"function",   builtin_function,   "[name 'body']",        "define or show functions"},
    {"unfunction", builtin_unfunction, "name...",              "remove functions"},
    {"return",     builtin_return,     "[n]",                  "return from a function"},
    {"source",     builtin_source,     "file [args]",          "run a file in this shell"},
    {".",          builtin_source,     "file [args]",          "same as source"},
    {"eval",       builtin_eval,       "args...",              "run arguments as a command"},
    {"exec",       builtin_exec,       "cmd [args]",           "replace the shell with cmd"},
    {"builtin",    builtin_builtin,    "name [args]",          "run a builtin, skipping functions"},
    {"type",       builtin_type,       "[-p] name...",         "show what a command name refers to"},
    {"history",    builtin_history,    "[-c] [n]",             "show (or clear) history"},
    {"jobs",       builtin_jobs,       "[-l]",                 "list background jobs"},
    {"fg",         builtin_fg,         "[%job]",               "bring a job to the foreground"},
    {"bg",         builtin_bg,         "[%job]",               "resume a stopped job in background"},
    {"wait",       builtin_wait,       "[%job|pid...]",        "wait for jobs to finish"},
    {"kill",       builtin_kill,       "[-SIG] pid|%job...",   "send a signal"},
    {"set",        builtin_set,        "[-o|+o opt] [-ex]",    "show or change shell options"},
    {"true",       builtin_true,       "",                     "succeed"},
    {"false",      builtin_false,      "",                     "fail"},
    {":",          builtin_true,       "",                     "do nothing, succeed"},
    {"clear",      builtin_clear,      "",                     "clear the screen"},
    {"exit",       builtin_exit,       "[n]",                  "exit the shell"},
    {"tsh",        builtin_tsh,        "<command>",            "tinyshell tools: theme, colors, config..."},
    {"help",       builtin_help,       "[topic|builtin]",      "this help"},
    {NULL, NULL, NULL, NULL}
};

builtin_fn find_builtin(const char *name)
{
    if (!name)
        return NULL;
    for (int i = 0; builtin_table[i].name; i++)
        if (!strcmp(builtin_table[i].name, name))
            return builtin_table[i].fn;
    return NULL;
}
