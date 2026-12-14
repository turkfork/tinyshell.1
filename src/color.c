#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>

#include "../include/color.h"
#include "../include/shell.h"
#include "../include/util.h"

int use_color_fd(int fd)
{
    if (!OPT(OPT_COLOR))
        return 0;
    if (getenv("NO_COLOR") || getenv("TINYSHELL_NO_COLOR"))
        return 0;
    return isatty(fd);
}

int use_color(void)
{
    return use_color_fd(STDOUT_FILENO);
}

static const char *names[] = {"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white", NULL};

static int color_index(const char *s)
{
    if (!strcasecmp(s, "purple"))
        return 5;
    for (int i = 0; names[i]; i++)
        if (!strcasecmp(s, names[i]))
            return i;
    return -1;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)tolower((unsigned char)c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Append the SGR parameters for one color token (fg or bg). Returns 0 if unknown. */
static int add_color(sbuf_t *b, const char *t, int bg)
{
    int base = bg ? 40 : 30;

    if (t[0] == '#')
    {
        size_t n = strlen(t + 1);
        int r, g, bl;
        if (n == 6)
        {
            r = hexval(t[1]) * 16 + hexval(t[2]);
            g = hexval(t[3]) * 16 + hexval(t[4]);
            bl = hexval(t[5]) * 16 + hexval(t[6]);
        }
        else if (n == 3)
        {
            r = hexval(t[1]) * 17;
            g = hexval(t[2]) * 17;
            bl = hexval(t[3]) * 17;
        }
        else
            return 0;
        if (r < 0 || g < 0 || bl < 0)
            return 0;
        sb_printf(b, ";%d;2;%d;%d;%d", bg ? 48 : 38, r, g, bl);
        return 1;
    }

    if (isdigit((unsigned char)t[0]))
    {
        int v = atoi(t);
        if (v < 0 || v > 255)
            return 0;
        sb_printf(b, ";%d;5;%d", bg ? 48 : 38, v);
        return 1;
    }

    if (!strcasecmp(t, "gray") || !strcasecmp(t, "grey"))
    {
        sb_printf(b, ";%d", base + 60);
        return 1;
    }
    if (!strcasecmp(t, "default"))
    {
        sb_printf(b, ";%d", base + 9);
        return 1;
    }

    int bright = 0;
    if (!strncasecmp(t, "bright-", 7)) { bright = 1; t += 7; }
    else if (!strncasecmp(t, "bright", 6)) { bright = 1; t += 6; }

    int idx = color_index(t);
    if (idx < 0)
        return 0;
    sb_printf(b, ";%d", base + idx + (bright ? 60 : 0));
    return 1;
}

static void build_spec(const char *spec, sbuf_t *codes)
{
    char *copy = xstrdup(spec);
    char *save = NULL;
    for (char *t = strtok_r(copy, " ,+", &save); t; t = strtok_r(NULL, " ,+", &save))
    {
        if (!strcasecmp(t, "reset") || !strcasecmp(t, "none") || !strcasecmp(t, "normal"))
            sb_puts(codes, ";0");
        else if (!strcasecmp(t, "bold"))
            sb_puts(codes, ";1");
        else if (!strcasecmp(t, "dim") || !strcasecmp(t, "faint"))
            sb_puts(codes, ";2");
        else if (!strcasecmp(t, "italic"))
            sb_puts(codes, ";3");
        else if (!strcasecmp(t, "underline"))
            sb_puts(codes, ";4");
        else if (!strcasecmp(t, "blink"))
            sb_puts(codes, ";5");
        else if (!strcasecmp(t, "reverse"))
            sb_puts(codes, ";7");
        else if (!strcasecmp(t, "strike"))
            sb_puts(codes, ";9");
        else if (!strncasecmp(t, "bg:", 3))
            add_color(codes, t + 3, 1);
        else if (!strncasecmp(t, "on-", 3) || !strncasecmp(t, "on_", 3))
            add_color(codes, t + 3, 1);
        else if (!strncasecmp(t, "fg:", 3))
            add_color(codes, t + 3, 0);
        else
            add_color(codes, t, 0);
    }
    free(copy);
}

#define RING 16
static char ring[RING][96];
static int ring_i = 0;

const char *color_spec_fd(int fd, const char *spec)
{
    if (!spec || !*spec || !use_color_fd(fd))
        return "";
    sbuf_t codes;
    sb_init(&codes);
    sb_puts(&codes, "");
    build_spec(spec, &codes);
    char *slot = ring[ring_i];
    ring_i = (ring_i + 1) % RING;
    if (codes.len == 0)
        slot[0] = '\0';
    else
        snprintf(slot, sizeof(ring[0]), "\033[%sm", codes.s + 1);
    sb_free(&codes);
    return slot;
}

const char *color_spec(const char *spec)
{
    return color_spec_fd(STDOUT_FILENO, spec);
}

const char *color_env(const char *var, const char *dflt)
{
    const char *v = getenv(var);
    return color_spec(v && *v ? v : dflt);
}

const char *c_reset_fd(int fd)
{
    return use_color_fd(fd) ? C_RESET : "";
}

const char *c_reset(void)
{
    return c_reset_fd(STDOUT_FILENO);
}
