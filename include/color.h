#ifndef COLOR_H
#define COLOR_H

#define C_RESET   "\033[0m"
#define C_BOLD    "\033[1m"
#define C_RED     "\033[31m"
#define C_GREEN   "\033[32m"
#define C_YELLOW  "\033[33m"
#define C_BLUE    "\033[34m"
#define C_MAGENTA "\033[35m"
#define C_CYAN    "\033[36m"

int use_color(void);           /* colors on stdout */
int use_color_fd(int fd);      /* colors on a given fd */

/*
 * Turn a color spec like "bold red", "#ff8800", "208", "bg:blue white"
 * into an escape sequence. Returns "" when colors are off.
 * Results live in a small ring buffer: use them right away.
 */
const char *color_spec(const char *spec);
const char *color_spec_fd(int fd, const char *spec);

/* color_spec(getenv(var) or dflt) */
const char *color_env(const char *var, const char *dflt);

const char *c_reset(void);
const char *c_reset_fd(int fd);

#endif
