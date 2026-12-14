#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>
#include <limits.h>
#include <locale.h>
#include <termios.h>
#include <sys/stat.h>
#include <sys/time.h>

#include "../include/shell.h"
#include "../include/input.h"
#include "../include/jobs.h"
#include "../include/plugin.h"
#include "../include/prompt.h"
#include "../include/util.h"
#include "../include/version.h"

static void on_sigint(int s)
{
    (void)s;
    sh_got_sigint = 1;
}

static void on_sigwinch(int s)
{
    (void)s;
    sh_got_sigwinch = 1;
}

static void usage(FILE *f)
{
    fprintf(f,
            "Usage: tinyshell [options] [script [args...]]\n"
            "\n"
            "  -c CMD [name args...]  run CMD and exit\n"
            "  -i                     force interactive mode\n"
            "  -e, -x                 exit on error / trace commands\n"
            "  --norc                 don't read ~/.tinyshellrc\n"
            "  -v, --version          print version\n"
            "  -h, --help             this help\n"
            "\n"
            "Inside the shell: help, help syntax, help keys, help prompt, tsh help\n");
}

static void init_job_control(void)
{
    /* wait until we're in the foreground */
    while (tcgetpgrp(STDIN_FILENO) != (sh.pgid = getpgrp()))
        kill(-sh.pgid, SIGTTIN);

    signal(SIGQUIT, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_sigint;
    sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = on_sigwinch;
    sigaction(SIGWINCH, &sa, NULL);

    pid_t me = getpid();
    if (sh.pgid != me && setpgid(me, me) == 0)
        sh.pgid = me;
    tcsetpgrp(STDIN_FILENO, sh.pgid);
    sh.have_tmodes = tcgetattr(STDIN_FILENO, &sh.tmodes) == 0;
}

static void set_title(void)
{
    char cwd[PATH_MAX], t[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd)))
        return;
    tilde_path(cwd, t, sizeof(t));
    printf("\033]0;%s\007", t);
    fflush(stdout);
}

static long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static int blank(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\n')
        s++;
    return *s == '\0';
}

static int repl(void)
{
    int warned_stopped = 0;

    for (;;)
    {
        if (sh.interactive)
        {
            jobs_reap(OPT(OPT_NOTIFY));
            run_hook("precmd", NULL);
            if (OPT(OPT_TITLE))
                set_title();
        }

        char *prompt = sh.interactive ? build_prompt() : xstrdup("");
        char *line = read_line(prompt);
        free(prompt);

        if (!line)
        {
            if (sh.interactive && jobs_stopped() && !warned_stopped)
            {
                fprintf(stderr, "tinyshell: there are stopped jobs (press Ctrl+D again to quit anyway)\n");
                warned_stopped = 1;
                continue;
            }
            break;
        }
        if (input_cancelled)
        {
            sh.last_status = 130;
            free(line);
            continue;
        }

        while (line_incomplete(line))
        {
            char *p2 = sh.interactive ? build_prompt2() : xstrdup("");
            char *more = read_line(p2);
            free(p2);
            if (!more || input_cancelled)
            {
                free(more);
                break;
            }
            sbuf_t b;
            sb_init(&b);
            sb_puts(&b, line);
            sb_putc(&b, '\n');
            sb_puts(&b, more);
            free(line);
            free(more);
            line = sb_steal(&b);
        }
        if (input_cancelled)
        {
            sh.last_status = 130;
            free(line);
            continue;
        }

        if (blank(line))
        {
            free(line);
            continue;
        }

        if (sh.interactive)
        {
            if (strchr(line, '!'))
            {
                int changed;
                char *x = history_expand(line, &changed);
                if (!x)
                {
                    sh.last_status = 1;
                    free(line);
                    continue;
                }
                if (changed)
                {
                    printf("%s\n", x);
                    free(line);
                    line = x;
                }
                else
                    free(x);
            }
            history_add(line);
            run_hook("preexec", line);
        }

        warned_stopped = 0;
        long t0 = now_ms();
        sh.last_status = run_line(line);
        sh.last_duration_ms = now_ms() - t0;
        free(line);
    }

    return sh.last_status;
}

int main(int argc, char **argv)
{
    setlocale(LC_CTYPE, "");

    static char *defpos[2] = {"tinyshell", NULL};
    defpos[0] = argv[0];
    sh.pid = getpid();
    sh.pos = defpos;
    sh.npos = 1;

    const char *cmd = NULL;
    int force_i = 0, norc = 0;
    int i = 1;

    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
    {
        const char *a = argv[i];
        if (!strcmp(a, "--"))
        {
            i++;
            break;
        }
        if (!strcmp(a, "-c"))
        {
            if (i + 1 >= argc)
            {
                fprintf(stderr, "tinyshell: -c requires an argument\n");
                return 2;
            }
            cmd = argv[++i];
            i++;
            break;
        }
        if (!strcmp(a, "-i")) force_i = 1;
        else if (!strcmp(a, "--norc")) norc = 1;
        else if (!strcmp(a, "-e")) shopts[OPT_ERREXIT].value = 1;
        else if (!strcmp(a, "-x")) shopts[OPT_XTRACE].value = 1;
        else if (!strcmp(a, "-l") || !strcmp(a, "--login")) { /* accepted for login shells */ }
        else if (!strcmp(a, "-v") || !strcmp(a, "--version"))
        {
            printf("TinyShell %s\n", TINYSHELL_VERSION_TAG);
            return 0;
        }
        else if (!strcmp(a, "-h") || !strcmp(a, "--help"))
        {
            usage(stdout);
            return 0;
        }
        else
        {
            fprintf(stderr, "tinyshell: unknown option %s\n", a);
            usage(stderr);
            return 2;
        }
    }

    if (cmd)
    {
        if (i < argc)
        {
            sh.pos = argv + i;
            sh.npos = argc - i;
        }
        init_plugins();
        return run_line(cmd);
    }

    if (i < argc)
    {
        init_plugins();
        return run_file(argv[i], argv + i);
    }

    sh.interactive = force_i || (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO));
    if (!getenv("SHELL"))
        setenv("SHELL", argv[0], 0);

    if (sh.interactive)
    {
        if (isatty(STDIN_FILENO))
            init_job_control();
        else
            sh.interactive = 0;
    }

    init_plugins();

    if (sh.interactive)
    {
        history_init();
        char lvl[16];
        const char *cur = getenv("TSH_LEVEL");
        snprintf(lvl, sizeof(lvl), "%d", cur ? atoi(cur) + 1 : 1);
        setenv("TSH_LEVEL", lvl, 1);
        if (!norc)
        {
            char *rc = rc_path();
            struct stat st;
            if (stat(rc, &st) == 0)
                run_file(rc, NULL);
            free(rc);
        }
        sh.last_status = 0;
    }

    int st = repl();
    if (sh.interactive)
        printf("exit\n");
    return st;
}
