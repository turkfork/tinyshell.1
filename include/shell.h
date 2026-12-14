#ifndef TSH_SHELL_H
#define TSH_SHELL_H

#include <signal.h>
#include <sys/types.h>
#include <termios.h>

typedef struct {
    int interactive;
    int last_status;
    long last_duration_ms;
    pid_t pid;               /* $$ */
    pid_t pgid;              /* shell's process group (interactive) */
    pid_t last_bg_pid;       /* $! */
    struct termios tmodes;   /* terminal modes to restore after a job */
    int have_tmodes;
    char **pos;              /* positional parameters: pos[0] is $0 */
    int npos;
    int func_depth;
    int func_return;         /* set by `return` to unwind a function */
} shell_t;

extern shell_t sh;
extern volatile sig_atomic_t sh_got_sigint;
extern volatile sig_atomic_t sh_got_sigwinch;

/* Shell options (see `set`) */
enum {
    OPT_AUTOCD,
    OPT_HIGHLIGHT,
    OPT_AUTOSUGGEST,
    OPT_HISTIGNORESPACE,
    OPT_HISTDEDUP,
    OPT_NOTIFY,
    OPT_ERREXIT,
    OPT_XTRACE,
    OPT_NOCLOBBER,
    OPT_TITLE,
    OPT_COLOR,
    OPT_COUNT
};

typedef struct {
    const char *name;
    int value;
    const char *desc;
} shopt_t;

extern shopt_t shopts[OPT_COUNT];
#define OPT(o) (shopts[(o)].value)
int opt_find(const char *name);

/* Running code */
int run_line(const char *input);
int run_file(const char *path, char **args);
int line_incomplete(const char *s);
char *capture_output(const char *cmd);
char *rc_path(void);
void run_hook(const char *name, const char *arg);

/* Aliases */
const char *alias_get(const char *name);
void alias_set(const char *name, const char *value);
int alias_unset(const char *name);
void alias_clear(void);
int alias_count(void);
const char *alias_name(int i);
const char *alias_value(int i);

/* Functions */
const char *func_get(const char *name);
void func_set(const char *name, const char *body);
int func_unset(const char *name);
int func_count(void);
const char *func_name(int i);
int func_call(const char *name, char **args);

#endif
