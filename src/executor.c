#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "../include/builtins.h"
#include "../include/command.h"
#include "../include/color.h"
#include "../include/complete.h"
#include "../include/executor.h"
#include "../include/jobs.h"
#include "../include/plugin.h"
#include "../include/shell.h"
#include "../include/util.h"

int is_internal(const char *name)
{
    if (!name)
        return 0;
    return func_get(name) != NULL || find_builtin(name) != NULL || find_plugin_cmd(name) != NULL;
}

/* Functions win over builtins (use `builtin cd` inside a `cd` function). */
int run_internal(char **args)
{
    if (func_get(args[0]))
        return func_call(args[0], args);
    builtin_fn b = find_builtin(args[0]);
    if (b)
        return b(args);
    tsh_cmd_fn f = find_plugin_cmd(args[0]);
    if (f)
        return f(args);
    return 127;
}

int apply_redirs(command_t *cmd)
{
    for (int i = 0; i < cmd->nredirs; i++)
    {
        redir_t *r = &cmd->redirs[i];
        int fd = -1;

        switch (r->type)
        {
            case R_IN:
                fd = open(r->target, O_RDONLY);
                break;
            case R_OUT:
                if (OPT(OPT_NOCLOBBER))
                {
                    struct stat st;
                    if (stat(r->target, &st) == 0 && S_ISREG(st.st_mode))
                    {
                        fprintf(stderr, "tinyshell: %s: file exists (noclobber is on; use >| to overwrite)\n",
                                r->target);
                        return -1;
                    }
                }
                fd = open(r->target, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                break;
            case R_CLOBBER:
                fd = open(r->target, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                break;
            case R_APPEND:
                fd = open(r->target, O_WRONLY | O_CREAT | O_APPEND, 0644);
                break;
            case R_DUP:
                if (r->dupfd < 0)
                {
                    close(r->fd);
                    continue;
                }
                if (fcntl(r->dupfd, F_GETFD) < 0)
                {
                    fprintf(stderr, "tinyshell: %d: bad file descriptor\n", r->dupfd);
                    return -1;
                }
                if (r->dupfd != r->fd && dup2(r->dupfd, r->fd) < 0)
                {
                    perror("tinyshell: dup2");
                    return -1;
                }
                continue;
            case R_HERESTR:
            {
                int p[2];
                if (pipe(p) < 0)
                {
                    perror("tinyshell: pipe");
                    return -1;
                }
                write_all(p[1], r->target, strlen(r->target));
                write_all(p[1], "\n", 1);
                close(p[1]);
                fd = p[0];
                break;
            }
        }

        if (fd < 0)
        {
            fprintf(stderr, "%stinyshell: %s: %s%s\n", color_spec_fd(2, "red"),
                    r->target, strerror(errno), c_reset_fd(2));
            return -1;
        }
        if (fd != r->fd)
        {
            dup2(fd, r->fd);
            close(fd);
        }
    }
    return 0;
}

static void set_assign(const char *a)
{
    const char *eq = strchr(a, '=');
    if (!eq)
        return;
    char *name = xstrndup(a, (size_t)(eq - a));
    setenv(name, eq + 1, 1);
    free(name);
}

/* Builtins, functions and plugins run inside the shell when they're alone. */
static int run_in_process(command_t *c)
{
    int saved[3] = {-1, -1, -1};
    fflush(stdout);
    fflush(stderr);
    if (c->nredirs)
        for (int i = 0; i < 3; i++)
            saved[i] = fcntl(i, F_DUPFD_CLOEXEC, 10);

    int status;
    if (apply_redirs(c) < 0)
        status = 1;
    else if (!c->args[0])
    {
        for (int i = 0; c->assigns[i]; i++)
            set_assign(c->assigns[i]);
        status = 0;
    }
    else
    {
        int na = 0;
        while (c->assigns[na])
            na++;
        char **names = xmalloc((size_t)(na + 1) * sizeof(char *));
        char **olds = xmalloc((size_t)(na + 1) * sizeof(char *));
        for (int i = 0; i < na; i++)
        {
            const char *eq = strchr(c->assigns[i], '=');
            names[i] = xstrndup(c->assigns[i], (size_t)(eq - c->assigns[i]));
            const char *old = getenv(names[i]);
            olds[i] = old ? xstrdup(old) : NULL;
            setenv(names[i], eq + 1, 1);
        }

        status = run_internal(c->args);

        for (int i = na - 1; i >= 0; i--)
        {
            if (olds[i])
                setenv(names[i], olds[i], 1);
            else
                unsetenv(names[i]);
            free(names[i]);
            free(olds[i]);
        }
        free(names);
        free(olds);
    }

    fflush(stdout);
    fflush(stderr);
    for (int i = 0; i < 3; i++)
        if (saved[i] >= 0)
        {
            dup2(saved[i], i);
            close(saved[i]);
        }
    return status;
}

static void child_signals_default(void)
{
    signal(SIGINT, SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGTSTP, SIG_DFL);
    signal(SIGTTIN, SIG_DFL);
    signal(SIGTTOU, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGWINCH, SIG_DFL);
}

static void exec_child(command_t *c)
{
    if (apply_redirs(c) < 0)
        _exit(1);
    for (int i = 0; c->assigns[i]; i++)
        set_assign(c->assigns[i]);
    if (c->subshell)
    {
        int st = run_line(c->subshell);
        fflush(stdout);
        fflush(stderr);
        _exit(st);
    }
    if (!c->args[0])
        _exit(0);

    if (is_internal(c->args[0]))
    {
        int st = run_internal(c->args);
        fflush(stdout);
        fflush(stderr);
        _exit(st);
    }

    execvp(c->args[0], c->args);
    int err = errno;
    const char *name = c->args[0];

    if (err == ENOENT && !strchr(name, '/'))
    {
        if (func_get("command_not_found_handler"))
        {
            int n = 0;
            while (c->args[n])
                n++;
            char **na = xmalloc((size_t)(n + 2) * sizeof(char *));
            na[0] = "command_not_found_handler";
            for (int i = 0; i <= n; i++)
                na[i + 1] = c->args[i];
            int st = func_call(na[0], na);
            fflush(stdout);
            _exit(st);
        }

        char *sug = suggest_command(name);
        fprintf(stderr, "%stinyshell: %s: command not found%s", color_spec_fd(2, "red"), name, c_reset_fd(2));
        if (sug)
            fprintf(stderr, " (did you mean %s%s%s?)", color_spec_fd(2, "bold"), sug, c_reset_fd(2));
        fprintf(stderr, "\n");
        free(sug);
        _exit(127);
    }

    if (err == ENOEXEC)
    {
        /* a script without #! — run it with ourselves */
        _exit(run_file(name, c->args));
    }

    struct stat st;
    if (err == EACCES && stat(name, &st) == 0 && S_ISDIR(st.st_mode))
        fprintf(stderr, "%stinyshell: %s: is a directory%s\n", color_spec_fd(2, "red"), name, c_reset_fd(2));
    else
        fprintf(stderr, "%stinyshell: %s: %s%s\n", color_spec_fd(2, "red"), name, strerror(err), c_reset_fd(2));
    _exit(err == ENOENT ? 127 : 126);
}

int execute_pipeline(pipeline_t *pl, int bg, const char *text)
{
    int n = pl->ncommands;
    if (n == 0)
        return 0;

    if (n == 1 && !bg)
    {
        command_t *c = &pl->commands[0];
        if (!c->subshell && (!c->args[0] || is_internal(c->args[0])))
            return run_in_process(c);
    }

    pid_t pgid = 0;
    pid_t *pids = xmalloc((size_t)n * sizeof(pid_t));
    int npids = 0;
    int in_fd = -1;

    fflush(stdout);
    fflush(stderr);

    for (int i = 0; i < n; i++)
    {
        int pfd[2] = {-1, -1};
        if (i < n - 1 && pipe(pfd) < 0)
        {
            perror("tinyshell: pipe");
            break;
        }

        pid_t pid = fork();
        if (pid < 0)
        {
            perror("tinyshell: fork");
            if (pfd[0] >= 0)
            {
                close(pfd[0]);
                close(pfd[1]);
            }
            break;
        }

        if (pid == 0)
        {
            if (sh.interactive)
            {
                pid_t me = getpid();
                if (pgid == 0)
                    pgid = me;
                setpgid(me, pgid);
                if (!bg)
                    tcsetpgrp(STDIN_FILENO, pgid);
            }
            sh.interactive = 0;
            child_signals_default();

            if (in_fd != -1)
            {
                dup2(in_fd, STDIN_FILENO);
                close(in_fd);
            }
            if (pfd[1] != -1)
            {
                dup2(pfd[1], STDOUT_FILENO);
                close(pfd[1]);
                close(pfd[0]);
            }
            exec_child(&pl->commands[i]);
        }

        if (sh.interactive)
        {
            if (pgid == 0)
                pgid = pid;
            setpgid(pid, pgid);
        }
        pids[npids++] = pid;

        if (in_fd != -1)
            close(in_fd);
        if (pfd[1] != -1)
            close(pfd[1]);
        in_fd = pfd[0];
    }
    if (in_fd != -1)
        close(in_fd);

    if (npids == 0)
    {
        free(pids);
        return 1;
    }

    job_t *j = job_add(pgid ? pgid : pids[0], pids, npids, text, bg);
    pid_t last = pids[npids - 1];
    free(pids);

    if (bg)
    {
        sh.last_bg_pid = last;
        if (sh.interactive)
            fprintf(stderr, "[%d] %d\n", job_id(j), (int)last);
        return 0;
    }
    return job_wait_fg(j);
}
