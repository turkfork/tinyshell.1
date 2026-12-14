/*
 * jobs.c — job table and job control: Ctrl+Z, jobs, fg, bg, wait, kill.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <termios.h>
#include <sys/wait.h>

#include "../include/jobs.h"
#include "../include/shell.h"
#include "../include/util.h"
#include "../include/color.h"

#define MAX_JOBS 64

struct job {
    int id;
    pid_t pgid;
    int n;
    pid_t *pids;
    int *status;
    char *state;       /* per process: 'r' running, 's' stopped, 'd' done */
    char *cmd;
    int bg;
    int notified;
    struct termios tmodes;
    int have_tmodes;
};

static job_t *jobs[MAX_JOBS];
static int cur_id = 0;

static void pick_current(void)
{
    cur_id = 0;
    for (int i = MAX_JOBS - 1; i >= 0; i--)
        if (jobs[i])
        {
            cur_id = jobs[i]->id;
            return;
        }
}

job_t *job_add(pid_t pgid, pid_t *pids, int n, const char *cmd, int bg)
{
    job_t *j = xmalloc(sizeof(*j));
    memset(j, 0, sizeof(*j));
    j->pgid = pgid;
    j->n = n;
    j->pids = xmalloc((size_t)n * sizeof(pid_t));
    memcpy(j->pids, pids, (size_t)n * sizeof(pid_t));
    j->status = xmalloc((size_t)n * sizeof(int));
    memset(j->status, 0, (size_t)n * sizeof(int));
    j->state = xmalloc((size_t)n);
    memset(j->state, 'r', (size_t)n);
    j->cmd = xstrdup(cmd ? cmd : "");
    j->bg = bg;

    for (int i = 0; i < MAX_JOBS; i++)
        if (!jobs[i])
        {
            jobs[i] = j;
            j->id = i + 1;
            break;
        }
    if (bg && j->id)
        cur_id = j->id;
    return j;
}

int job_id(const job_t *j)
{
    return j->id;
}

static void job_free(job_t *j)
{
    if (j->id > 0 && jobs[j->id - 1] == j)
        jobs[j->id - 1] = NULL;
    int was_cur = (j->id == cur_id);
    free(j->pids);
    free(j->status);
    free(j->state);
    free(j->cmd);
    free(j);
    if (was_cur)
        pick_current();
}

static job_t *find_pid(pid_t pid, int *idx)
{
    for (int i = 0; i < MAX_JOBS; i++)
    {
        job_t *j = jobs[i];
        if (!j)
            continue;
        for (int k = 0; k < j->n; k++)
            if (j->pids[k] == pid)
            {
                *idx = k;
                return j;
            }
    }
    return NULL;
}

static void mark(job_t *j, int i, int status)
{
    if (WIFSTOPPED(status))
        j->state[i] = 's';
#ifdef WIFCONTINUED
    else if (WIFCONTINUED(status))
        j->state[i] = 'r';
#endif
    else
    {
        j->state[i] = 'd';
        j->status[i] = status;
    }
}

static int jstate(const job_t *j)
{
    int running = 0, stopped = 0;
    for (int i = 0; i < j->n; i++)
    {
        if (j->state[i] == 'r')
            running++;
        else if (j->state[i] == 's')
            stopped++;
    }
    return running ? 'r' : stopped ? 's' : 'd';
}

static int job_code(const job_t *j)
{
    int st = j->status[j->n - 1];
    if (WIFEXITED(st))
        return WEXITSTATUS(st);
    if (WIFSIGNALED(st))
        return 128 + WTERMSIG(st);
    return 0;
}

static void mark_pid(pid_t pid, int status, job_t *fallback)
{
    int idx;
    job_t *o = find_pid(pid, &idx);
    if (!o && fallback)
    {
        for (int k = 0; k < fallback->n; k++)
            if (fallback->pids[k] == pid)
            {
                mark(fallback, k, status);
                return;
            }
    }
    if (o)
        mark(o, idx, status);
}

int job_wait_fg(job_t *j)
{
    if (sh.interactive)
        tcsetpgrp(STDIN_FILENO, j->pgid);

    while (jstate(j) == 'r')
    {
        int status;
        pid_t pid = waitpid(-1, &status, WUNTRACED);
        if (pid < 0)
        {
            if (errno == EINTR)
                continue;
            for (int i = 0; i < j->n; i++)
                if (j->state[i] == 'r')
                    j->state[i] = 'd';
            break;
        }
        mark_pid(pid, status, j);
    }

    if (sh.interactive)
    {
        tcsetpgrp(STDIN_FILENO, sh.pgid);
        if (jstate(j) == 's')
            j->have_tmodes = tcgetattr(STDIN_FILENO, &j->tmodes) == 0;
        if (sh.have_tmodes)
            tcsetattr(STDIN_FILENO, TCSADRAIN, &sh.tmodes);
    }

    if (jstate(j) == 's')
    {
        j->bg = 1;
        j->notified = 1;
        if (j->id)
            cur_id = j->id;
        fprintf(stderr, "\n%s[%d]+  Stopped%s                 %s\n",
                color_spec_fd(2, "yellow"), j->id, c_reset_fd(2), j->cmd);
        return 128 + SIGTSTP;
    }

    int st = j->status[j->n - 1];
    int code = job_code(j);
    if (WIFSIGNALED(st))
    {
        int sig = WTERMSIG(st);
        if (sig == SIGINT)
            fputc('\n', stderr);
        else if (sig != SIGPIPE)
        {
            fprintf(stderr, "%s%s", color_spec_fd(2, "red"), strsignal(sig));
#ifdef WCOREDUMP
            if (WCOREDUMP(st))
                fprintf(stderr, " (core dumped)");
#endif
            fprintf(stderr, "%s\n", c_reset_fd(2));
        }
    }
    job_free(j);
    return code;
}

static void jobs_update(void)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG | WUNTRACED
#ifdef WCONTINUED
                          | WCONTINUED
#endif
                          )) > 0)
        mark_pid(pid, status, NULL);
}

static void print_job(const job_t *j, int long_fmt)
{
    int s = jstate(j);
    char mark_c = j->id == cur_id ? '+' : '-';
    char state[32];
    const char *col;
    if (s == 'r')
    {
        snprintf(state, sizeof(state), "Running");
        col = "green";
    }
    else if (s == 's')
    {
        snprintf(state, sizeof(state), "Stopped");
        col = "yellow";
    }
    else
    {
        int code = job_code(j);
        if (code)
            snprintf(state, sizeof(state), "Exit %d", code);
        else
            snprintf(state, sizeof(state), "Done");
        col = code ? "red" : "dim";
    }

    printf("[%d]%c  %s%-10s%s ", j->id, mark_c, color_spec(col), state, c_reset());
    if (long_fmt)
        printf("%d ", (int)j->pids[0]);
    printf("%s\n", j->cmd);
}

void jobs_reap(int notify)
{
    jobs_update();
    for (int i = 0; i < MAX_JOBS; i++)
    {
        job_t *j = jobs[i];
        if (!j)
            continue;
        int s = jstate(j);
        if (s == 'd')
        {
            if (notify && sh.interactive && j->bg)
            {
                fflush(stdout);
                int out = dup(STDOUT_FILENO);
                dup2(STDERR_FILENO, STDOUT_FILENO);
                print_job(j, 0);
                fflush(stdout);
                dup2(out, STDOUT_FILENO);
                close(out);
            }
            job_free(j);
        }
        else if (s == 's' && j->bg && !j->notified && notify && sh.interactive)
        {
            j->notified = 1;
            fprintf(stderr, "[%d]+  Stopped                 %s\n", j->id, j->cmd);
        }
    }
}

int jobs_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i])
            n++;
    return n;
}

int jobs_stopped(void)
{
    int n = 0;
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i] && jstate(jobs[i]) == 's')
            n++;
    return n;
}

/* %n, %+, %%, %-, %prefix, n */
static job_t *parse_spec(const char *s)
{
    if (!s || !strcmp(s, "%") || !strcmp(s, "%%") || !strcmp(s, "%+") || !strcmp(s, "+"))
        return cur_id ? jobs[cur_id - 1] : NULL;
    if (*s == '%')
        s++;
    if (!strcmp(s, "-"))
    {
        for (int i = MAX_JOBS - 1; i >= 0; i--)
            if (jobs[i] && jobs[i]->id != cur_id)
                return jobs[i];
        return NULL;
    }
    if (isdigit((unsigned char)*s))
    {
        int id = atoi(s);
        return (id >= 1 && id <= MAX_JOBS) ? jobs[id - 1] : NULL;
    }
    for (int i = MAX_JOBS - 1; i >= 0; i--)
        if (jobs[i] && starts_with(jobs[i]->cmd, s))
            return jobs[i];
    return NULL;
}

int builtin_jobs(char **args)
{
    int long_fmt = args[1] && !strcmp(args[1], "-l");
    jobs_update();
    for (int i = 0; i < MAX_JOBS; i++)
    {
        job_t *j = jobs[i];
        if (!j)
            continue;
        print_job(j, long_fmt);
        if (jstate(j) == 'd')
            job_free(j);
    }
    return 0;
}

static void signal_job(job_t *j, int sig)
{
    if (sh.interactive)
        kill(-j->pgid, sig);
    else
        for (int i = 0; i < j->n; i++)
            kill(j->pids[i], sig);
}

int builtin_fg(char **args)
{
    if (!sh.interactive)
    {
        fprintf(stderr, "fg: no job control\n");
        return 1;
    }
    jobs_update();
    job_t *j = parse_spec(args[1]);
    if (!j)
    {
        fprintf(stderr, "fg: %s: no such job\n", args[1] ? args[1] : "current");
        return 1;
    }
    printf("%s\n", j->cmd);
    fflush(stdout);
    if (j->have_tmodes)
        tcsetattr(STDIN_FILENO, TCSADRAIN, &j->tmodes);
    tcsetpgrp(STDIN_FILENO, j->pgid);
    for (int i = 0; i < j->n; i++)
        if (j->state[i] == 's')
            j->state[i] = 'r';
    j->bg = 0;
    j->notified = 0;
    signal_job(j, SIGCONT);
    return job_wait_fg(j);
}

int builtin_bg(char **args)
{
    jobs_update();
    job_t *j = parse_spec(args[1]);
    if (!j)
    {
        fprintf(stderr, "bg: %s: no such job\n", args[1] ? args[1] : "current");
        return 1;
    }
    for (int i = 0; i < j->n; i++)
        if (j->state[i] == 's')
            j->state[i] = 'r';
    j->bg = 1;
    j->notified = 0;
    signal_job(j, SIGCONT);
    printf("[%d]+ %s &\n", j->id, j->cmd);
    return 0;
}

static int wait_job(job_t *j)
{
    while (jstate(j) == 'r')
    {
        int st;
        pid_t pid = waitpid(-1, &st, 0);
        if (pid < 0)
        {
            if (errno == EINTR)
            {
                if (sh_got_sigint)
                {
                    sh_got_sigint = 0;
                    return 130;
                }
                continue;
            }
            for (int i = 0; i < j->n; i++)
                if (j->state[i] == 'r')
                    j->state[i] = 'd';
            break;
        }
        mark_pid(pid, st, j);
    }
    if (jstate(j) != 'd')
        return 128 + SIGTSTP;
    int code = job_code(j);
    job_free(j);
    return code;
}

int builtin_wait(char **args)
{
    int code = 0;
    if (!args[1])
    {
        for (int i = 0; i < MAX_JOBS; i++)
            if (jobs[i] && jstate(jobs[i]) == 'r')
            {
                code = wait_job(jobs[i]);
                if (code == 130)
                    return code;
            }
        return 0;
    }

    for (int i = 1; args[i]; i++)
    {
        job_t *j = NULL;
        if (args[i][0] == '%')
            j = parse_spec(args[i]);
        else
        {
            int idx;
            j = find_pid((pid_t)atoi(args[i]), &idx);
        }
        if (!j)
        {
            fprintf(stderr, "wait: %s: no such job\n", args[i]);
            code = 127;
            continue;
        }
        code = wait_job(j);
    }
    return code;
}

static const struct {
    const char *name;
    int sig;
} signames[] = {
    {"HUP", SIGHUP}, {"INT", SIGINT}, {"QUIT", SIGQUIT}, {"KILL", SIGKILL},
    {"TERM", SIGTERM}, {"STOP", SIGSTOP}, {"TSTP", SIGTSTP}, {"CONT", SIGCONT},
    {"USR1", SIGUSR1}, {"USR2", SIGUSR2}, {"ALRM", SIGALRM}, {"WINCH", SIGWINCH},
    {"PIPE", SIGPIPE}, {"CHLD", SIGCHLD}, {"TTIN", SIGTTIN}, {"TTOU", SIGTTOU},
    {NULL, 0}
};

static int sig_parse(const char *s)
{
    if (isdigit((unsigned char)*s))
        return atoi(s);
    if (strncasecmp(s, "SIG", 3) == 0)
        s += 3;
    for (int i = 0; signames[i].name; i++)
        if (strcasecmp(s, signames[i].name) == 0)
            return signames[i].sig;
    return -1;
}

int builtin_kill(char **args)
{
    if (!args[1])
    {
        fprintf(stderr, "usage: kill [-s SIG | -SIG] pid|%%job ...   kill -l\n");
        return 2;
    }
    if (!strcmp(args[1], "-l"))
    {
        for (int i = 0; signames[i].name; i++)
            printf("%2d) SIG%s\n", signames[i].sig, signames[i].name);
        return 0;
    }

    int sig = SIGTERM, i = 1;
    if (!strcmp(args[1], "-s") && args[2])
    {
        sig = sig_parse(args[2]);
        i = 3;
    }
    else if (args[1][0] == '-' && args[1][1])
    {
        sig = sig_parse(args[1] + 1);
        i = 2;
    }
    if (sig < 0)
    {
        fprintf(stderr, "kill: unknown signal\n");
        return 2;
    }

    int st = 0;
    for (; args[i]; i++)
    {
        if (args[i][0] == '%')
        {
            job_t *j = parse_spec(args[i]);
            if (!j)
            {
                fprintf(stderr, "kill: %s: no such job\n", args[i]);
                st = 1;
                continue;
            }
            signal_job(j, sig);
            if (sig != SIGCONT && sig != SIGSTOP && sig != SIGTSTP && jstate(j) == 's')
            {
                signal_job(j, SIGCONT);
                sig = SIGCONT;
            }
            if (sig == SIGCONT)
                for (int k = 0; k < j->n; k++)
                    if (j->state[k] == 's')
                        j->state[k] = 'r';
        }
        else if (kill((pid_t)atoi(args[i]), sig) < 0)
        {
            fprintf(stderr, "kill: %s: %s\n", args[i], strerror(errno));
            st = 1;
        }
    }
    return st;
}
