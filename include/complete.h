#ifndef TSH_COMPLETE_H
#define TSH_COMPLETE_H

#include "util.h"

void collect_commands(const char *prefix, strvec_t *out);
void collect_files(const char *word, int dirs_only, strvec_t *out);
void collect_vars(const char *prefix, strvec_t *out);
int command_exists(const char *name);
char *suggest_command(const char *name);

#endif
