#ifndef BUILTINS_H
#define BUILTINS_H

typedef int (*builtin_fn)(char **args);

typedef struct {
    const char *name;
    builtin_fn fn;
    const char *usage;
    const char *desc;
} builtin_t;

extern const builtin_t builtin_table[];

builtin_fn find_builtin(const char *name);
int builtin_cd(char **args);

#endif
