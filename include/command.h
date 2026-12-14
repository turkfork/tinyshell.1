#ifndef COMMAND_H
#define COMMAND_H

typedef enum {
    R_IN,        /* n<  file  */
    R_OUT,       /* n>  file  */
    R_APPEND,    /* n>> file  */
    R_CLOBBER,   /* n>| file  (ignores noclobber) */
    R_DUP,       /* n>&m, n<&m, n>&- */
    R_HERESTR    /* <<< word  */
} redir_type_t;

typedef struct {
    int fd;
    redir_type_t type;
    char *target;   /* file name / here-string; NULL for R_DUP */
    int dupfd;      /* R_DUP: source fd, -1 means close */
} redir_t;

typedef struct {
    char **args;      /* NULL-terminated, may be empty (args[0] == NULL) */
    char **assigns;   /* NAME=value prefixes, NULL-terminated */
    redir_t *redirs;
    int nredirs;
    char *subshell;   /* ( ... ) body, run in a child shell */
} command_t;

typedef struct {
    command_t *commands;
    int ncommands;
} pipeline_t;

void free_command(command_t *cmd);
void free_pipeline(pipeline_t *pl);

#endif
