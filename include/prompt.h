#ifndef PROMPT_H
#define PROMPT_H

typedef struct {
    const char *name;
    const char *fmt;
    const char *desc;
} theme_t;

char *prompt_render(const char *fmt);
char *build_prompt(void);
char *build_prompt2(void);

int theme_count(void);
const theme_t *theme_at(int i);
const theme_t *theme_find(const char *name);

#endif
