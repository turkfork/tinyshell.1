/*
 * prompt.c — prompt templates and themes.
 *
 * A prompt is a template string (TSH_PROMPT, or the theme named by TSH_THEME):
 *
 *   \u user   \h host   \H full host   \w cwd (~)   \W cwd basename
 *   \$ # for root, else $   \t HH:MM:SS   \T HH:MM   \D YYYY-MM-DD
 *   \? last exit code       \n newline    \\ backslash  \{ literal {
 *
 *   Conditional (empty when they don't apply):
 *   \s exit code if non-zero   \g git branch   \d duration of last command
 *   \j number of jobs          \v python virtualenv / conda env
 *
 *   \( ... \)  group: dropped entirely if a conditional inside it is empty
 *   {spec}     color: {bold red} {#ff8800} {208} {bg:blue white} {reset}
 *   {status}   green when the last command succeeded, red when it failed
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <time.h>
#include <sys/stat.h>

#include "../include/prompt.h"
#include "../include/color.h"
#include "../include/shell.h"
#include "../include/util.h"
#include "../include/jobs.h"

static const theme_t themes[] = {
    {"default",
     "{bold green}\\u@\\h{reset} {bold cyan}\\w{reset}\\( {magenta}(\\g){reset}\\)"
     "\\( {yellow}\\d{reset}\\)\\( {bold red}[\\s]{reset}\\) \\$ ",
     "user@host, directory, git branch, slow-command timer, exit code"},
    {"minimal",
     "{bold blue}\\W{reset}\\( {dim}\\g{reset}\\) {status}\xe2\x9d\xaf{reset} ",
     "directory and a \xe2\x9d\xaf that turns red when a command fails"},
    {"arrow",
     "\\n{bold cyan}\\w{reset}\\( on {bold magenta}\\g{reset}\\)\\( via {yellow}\\v{reset}\\)"
     "\\( took {yellow}\\d{reset}\\)\\( {dim}\\j job(s){reset}\\)\\n{status}\xe2\x9d\xaf{reset} ",
     "two lines: details on top, a clean input line below"},
    {"lambda",
     "{bold magenta}\xce\xbb{reset} {cyan}\\W{reset}\\( {dim}git:{reset}{magenta}\\g{reset}\\) {status}\xe2\x86\x92{reset} ",
     "lambda, directory, git branch"},
    {"blocks",
     "{bold black bg:blue} \\u {reset}{black bg:cyan} \\w {reset}"
     "\\({black bg:magenta} \\g {reset}\\)\\({bold white bg:red} \\s {reset}\\) ",
     "colored blocks"},
    {"time",
     "{dim}[\\t]{reset} {green}\\u{reset}:{bold blue}\\w{reset}\\( {red}\\s{reset}\\)\\$ ",
     "clock, user and directory"},
    {"retro",
     "{bold green}\\u@\\h{reset}:{bold blue}\\W{reset}\\( {yellow}(\\g){reset}\\)> ",
     "old-school terminal look"},
    {"classic",
     "\\u@\\h:\\w\\$ ",
     "plain, no colors"},
};

int theme_count(void)
{
    return (int)(sizeof(themes) / sizeof(themes[0]));
}

const theme_t *theme_at(int i)
{
    return (i >= 0 && i < theme_count()) ? &themes[i] : NULL;
}

const theme_t *theme_find(const char *name)
{
    if (!name)
        return NULL;
    for (int i = 0; i < theme_count(); i++)
        if (!strcmp(themes[i].name, name))
            return &themes[i];
    return NULL;
}

static int git_branch(char *out, size_t n)
{
    char dir[PATH_MAX];
    if (!getcwd(dir, sizeof(dir)))
        return 0;

    for (;;)
    {
        char path[PATH_MAX + 8];
        snprintf(path, sizeof(path), "%s/.git", dir);
        struct stat st;
        if (stat(path, &st) == 0)
        {
            char head[PATH_MAX * 2 + 16];
            if (S_ISDIR(st.st_mode))
                snprintf(head, sizeof(head), "%s/HEAD", path);
            else
            {
                /* worktrees / submodules: ".git" is a file with "gitdir: <path>" */
                FILE *f = fopen(path, "r");
                if (!f)
                    return 0;
                char line[PATH_MAX];
                int ok = fgets(line, sizeof(line), f) != NULL;
                fclose(f);
                if (!ok)
                    return 0;
                line[strcspn(line, "\r\n")] = '\0';
                if (strncmp(line, "gitdir: ", 8) != 0)
                    return 0;
                const char *gd = line + 8;
                if (gd[0] == '/')
                    snprintf(head, sizeof(head), "%s/HEAD", gd);
                else
                    snprintf(head, sizeof(head), "%s/%s/HEAD", dir, gd);
            }

            FILE *f = fopen(head, "r");
            if (!f)
                return 0;
            char line[256];
            int ok = fgets(line, sizeof(line), f) != NULL;
            fclose(f);
            if (!ok)
                return 0;
            line[strcspn(line, "\r\n")] = '\0';
            if (!strncmp(line, "ref: refs/heads/", 16))
                snprintf(out, n, "%s", line + 16);
            else if (!strncmp(line, "ref: ", 5))
                snprintf(out, n, "%s", line + 5);
            else
                snprintf(out, n, "%.7s", line);
            return 1;
        }

        char *sl = strrchr(dir, '/');
        if (!sl)
            return 0;
        if (sl == dir)
        {
            if (dir[1] == '\0')
                return 0;
            dir[1] = '\0';
        }
        else
            *sl = '\0';
    }
}

static void fmt_duration(long ms, char *out, size_t n)
{
    if (ms < 60000)
        snprintf(out, n, "%.1fs", (double)ms / 1000.0);
    else if (ms < 3600000)
        snprintf(out, n, "%ldm%lds", ms / 60000, (ms / 1000) % 60);
    else
        snprintf(out, n, "%ldh%ldm", ms / 3600000, (ms / 60000) % 60);
}

static void cwd_display(char *out, size_t n, int base_only)
{
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd)))
    {
        snprintf(out, n, "?");
        return;
    }

    char t[PATH_MAX];
    tilde_path(cwd, t, sizeof(t));

    if (base_only)
    {
        if (!strcmp(t, "/") || !strcmp(t, "~"))
        {
            snprintf(out, n, "%s", t);
            return;
        }
        const char *sl = strrchr(t, '/');
        snprintf(out, n, "%s", sl ? sl + 1 : t);
        return;
    }

    const char *trim = getenv("TSH_PROMPT_DIRTRIM");
    int keep = trim ? atoi(trim) : 0;
    if (keep > 0)
    {
        int count = 0;
        const char *p = t + strlen(t);
        while (p > t)
        {
            p--;
            if (*p == '/' && ++count == keep)
            {
                if (p > t + 1)
                {
                    snprintf(out, n, "\xe2\x80\xa6%s", p);
                    return;
                }
                break;
            }
        }
    }
    snprintf(out, n, "%s", t);
}

char *prompt_render(const char *fmt)
{
    sbuf_t o;
    sb_init(&o);
    sb_puts(&o, "");

    struct {
        size_t start;
        int empty;
    } grp[16];
    int ng = 0;

    for (const char *p = fmt; *p; p++)
    {
        if (*p == '{')
        {
            const char *e = strchr(p, '}');
            if (e && e - p < 80)
            {
                char spec[80];
                memcpy(spec, p + 1, (size_t)(e - p - 1));
                spec[e - p - 1] = '\0';
                if (!strcmp(spec, "status"))
                    sb_puts(&o, sh.last_status ? color_env("TSH_COLOR_PROMPT_ERR", "bold red")
                                               : color_env("TSH_COLOR_PROMPT_OK", "bold green"));
                else
                    sb_puts(&o, color_spec(spec));
                p = e;
                continue;
            }
            sb_putc(&o, '{');
            continue;
        }

        if (*p != '\\' || !p[1])
        {
            sb_putc(&o, *p);
            continue;
        }

        p++;
        char tmp[PATH_MAX + 8];
        tmp[0] = '\0';
        int cond = 0;
        time_t now = time(NULL);
        struct tm *tm = localtime(&now);

        switch (*p)
        {
            case 'u':
            {
                const char *u = getenv("USER");
                snprintf(tmp, sizeof(tmp), "%s", u ? u : "?");
                break;
            }
            case 'h':
            case 'H':
                if (gethostname(tmp, sizeof(tmp)) != 0)
                    snprintf(tmp, sizeof(tmp), "?");
                tmp[sizeof(tmp) - 1] = '\0';
                if (*p == 'h')
                    tmp[strcspn(tmp, ".")] = '\0';
                break;
            case 'w':
                cwd_display(tmp, sizeof(tmp), 0);
                break;
            case 'W':
                cwd_display(tmp, sizeof(tmp), 1);
                break;
            case '$':
                snprintf(tmp, sizeof(tmp), "%s", geteuid() == 0 ? "#" : "$");
                break;
            case 'n':
                snprintf(tmp, sizeof(tmp), "\n");
                break;
            case '\\':
            case '{':
            case '}':
                snprintf(tmp, sizeof(tmp), "%c", *p);
                break;
            case 'e':
                snprintf(tmp, sizeof(tmp), "\033");
                break;
            case 't':
                strftime(tmp, sizeof(tmp), "%H:%M:%S", tm);
                break;
            case 'T':
                strftime(tmp, sizeof(tmp), "%H:%M", tm);
                break;
            case 'D':
                strftime(tmp, sizeof(tmp), "%Y-%m-%d", tm);
                break;
            case '?':
                snprintf(tmp, sizeof(tmp), "%d", sh.last_status);
                break;
            case 's':
                cond = 1;
                if (sh.last_status)
                    snprintf(tmp, sizeof(tmp), "%d", sh.last_status);
                break;
            case 'g':
                cond = 1;
                git_branch(tmp, sizeof(tmp));
                break;
            case 'd':
            {
                cond = 1;
                const char *m = getenv("TSH_DURATION_MIN");
                long min = m ? atol(m) : 2000;
                if (sh.last_duration_ms >= min && sh.last_duration_ms > 0)
                    fmt_duration(sh.last_duration_ms, tmp, sizeof(tmp));
                break;
            }
            case 'j':
            {
                cond = 1;
                int n = jobs_count();
                if (n)
                    snprintf(tmp, sizeof(tmp), "%d", n);
                break;
            }
            case 'v':
            {
                cond = 1;
                const char *v = getenv("VIRTUAL_ENV");
                if (v && *v)
                {
                    const char *sl = strrchr(v, '/');
                    snprintf(tmp, sizeof(tmp), "%s", sl ? sl + 1 : v);
                }
                else if ((v = getenv("CONDA_DEFAULT_ENV")) && *v)
                    snprintf(tmp, sizeof(tmp), "%s", v);
                break;
            }
            case '(':
                if (ng < 16)
                {
                    grp[ng].start = o.len;
                    grp[ng].empty = 0;
                    ng++;
                }
                continue;
            case ')':
                if (ng > 0)
                {
                    ng--;
                    if (grp[ng].empty)
                    {
                        o.len = grp[ng].start;
                        o.s[o.len] = '\0';
                    }
                }
                continue;
            default:
                snprintf(tmp, sizeof(tmp), "\\%c", *p);
                break;
        }

        if (cond && !tmp[0] && ng > 0)
            grp[ng - 1].empty = 1;
        sb_puts(&o, tmp);
    }

    sb_puts(&o, c_reset());
    return sb_steal(&o);
}

char *build_prompt(void)
{
    const char *fmt = getenv("TSH_PROMPT");
    if (!fmt || !*fmt)
    {
        const theme_t *t = theme_find(getenv("TSH_THEME"));
        fmt = t ? t->fmt : themes[0].fmt;
    }
    return prompt_render(fmt);
}

char *build_prompt2(void)
{
    const char *fmt = getenv("TSH_PROMPT2");
    return prompt_render(fmt && *fmt ? fmt : "{dim}\xe2\x80\xa6{reset} ");
}
