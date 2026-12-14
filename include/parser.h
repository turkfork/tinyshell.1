#ifndef PARSER_H
#define PARSER_H

#include "command.h"

/* Parse and expand one pipeline (no ; && || or trailing &). 0 on success. */
int parse_pipeline(const char *src, pipeline_t *out);

/* p points just past "$(" or "(" — returns pointer to the matching ')' or to the NUL. */
const char *find_close_paren(const char *p);

long arith_eval(const char *expr, int *err);

#endif
