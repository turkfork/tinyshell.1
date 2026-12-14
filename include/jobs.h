#ifndef TSH_JOBS_H
#define TSH_JOBS_H

#include <sys/types.h>

typedef struct job job_t;

job_t *job_add(pid_t pgid, pid_t *pids, int n, const char *cmd, int bg);
int job_id(const job_t *j);
int job_wait_fg(job_t *j);
void jobs_reap(int notify);
int jobs_count(void);
int jobs_stopped(void);

int builtin_jobs(char **args);
int builtin_fg(char **args);
int builtin_bg(char **args);
int builtin_wait(char **args);
int builtin_kill(char **args);

#endif
