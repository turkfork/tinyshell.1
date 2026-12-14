#ifndef EXECUTOR_H
#define EXECUTOR_H

#include "command.h"

int execute_pipeline(pipeline_t *pl, int background, const char *text);
int is_internal(const char *name);
int run_internal(char **args);
int apply_redirs(command_t *cmd);

#endif
