#ifndef INPUT_H
#define INPUT_H

/* Read a line with the interactive editor (or plainly if stdin is not a tty).
 * Returns a malloc'd line, or NULL on EOF. */
char *read_line(const char *prompt);
extern int input_cancelled;   /* set when the last read_line was cancelled with Ctrl+C */

void history_init(void);
void history_add(const char *line);
int history_len(void);
const char *history_at(int i);
void history_clear(void);
char *history_expand(const char *line, int *changed);

#endif
