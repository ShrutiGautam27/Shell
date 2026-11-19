/*
 * history.c - command history.
 *
 * Lines are kept in memory (and in GNU readline's list for the arrow keys).
 * In interactive mode they are loaded from / saved to ~/.minishell_history.
 *
 * History expansion:  !!  (last command)   !n  (command number n)
 *                     !-n (n commands back) !str (last command starting with str)
 */
#include "minishell.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef USE_READLINE
#include <readline/history.h>
#endif

static char **g_hist;      /* g_hist[0 .. g_len-1] */
static int    g_len;
static int    g_base;      /* number of entries dropped from the front */

static const char *hist_path(void)
{
    static char path[PATH_MAX];
    const char *home = getenv("HOME");
    if (!home || !*home)
        return NULL;
    snprintf(path, sizeof path, "%s/%s", home, HISTORY_FILE);
    return path;
}

void hist_add(const char *line)
{
    if (!line || is_blank(line))
        return;
    if (g_len > 0 && strcmp(g_hist[g_len - 1], line) == 0)
        return;                                   /* skip consecutive dups */
    if (g_len == HISTORY_MAX) {
        free(g_hist[0]);
        memmove(g_hist, g_hist + 1, (HISTORY_MAX - 1) * sizeof(char *));
        g_len--;
        g_base++;
    }
    g_hist[g_len++] = xstrdup(line);
#ifdef USE_READLINE
    add_history(line);
#endif
}

void hist_init(void)
{
    g_hist = xmalloc(HISTORY_MAX * sizeof(char *));
    g_len  = 0;
    g_base = 0;

    if (!g_shell.interactive)
        return;
    const char *path = hist_path();
    FILE       *f    = path ? fopen(path, "r") : NULL;
    if (!f)
        return;
    char  *line = NULL;
    size_t cap  = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) >= 0) {
        if (n > 0 && line[n - 1] == '\n')
            line[n - 1] = '\0';
        hist_add(line);
    }
    free(line);
    fclose(f);
}

void hist_save(void)
{
    if (!g_shell.interactive)
        return;
    const char *path = hist_path();
    FILE       *f    = path ? fopen(path, "w") : NULL;
    if (!f)
        return;
    for (int i = 0; i < g_len; i++)
        fprintf(f, "%s\n", g_hist[i]);
    fclose(f);
}

const char *hist_get(int number)
{
    int idx = number - g_base - 1;
    if (idx < 0 || idx >= g_len)
        return NULL;
    return g_hist[idx];
}

void hist_print(int last_n)
{
    int start = 0;
    if (last_n >= 0 && last_n < g_len)
        start = g_len - last_n;
    for (int i = start; i < g_len; i++)
        printf("%5d  %s\n", g_base + i + 1, g_hist[i]);
}

void hist_clear(void)
{
    for (int i = 0; i < g_len; i++)
        free(g_hist[i]);
    g_len  = 0;
    g_base = 0;
#ifdef USE_READLINE
    clear_history();
#endif
}

void hist_free(void)
{
    if (!g_hist)
        return;
    for (int i = 0; i < g_len; i++)
        free(g_hist[i]);
    free(g_hist);
    g_hist = NULL;
    g_len  = 0;
}

/*
 * Return a newly allocated copy of line with history references replaced,
 * or NULL (after printing an error) if a reference cannot be resolved.
 */
char *hist_expand(const char *line, int *changed)
{
    sbuf_t out;
    int    in_sq = 0, in_dq = 0;
    size_t i     = 0;

    *changed = 0;
    sb_init(&out);

    while (line[i]) {
        char c = line[i];

        if (c == '\\' && line[i + 1] == '!' && !in_sq) {
            sb_putc(&out, '\\');
            sb_putc(&out, '!');
            i += 2;
            continue;
        }
        if (c == '\'' && !in_dq)
            in_sq = !in_sq;
        else if (c == '"' && !in_sq)
            in_dq = !in_dq;

        if (c == '!' && !in_sq) {
            char        n     = line[i + 1];
            const char *event = NULL;
            size_t      len   = 0;

            if (n == '!') {
                event = hist_get(g_base + g_len);
                len   = 2;
            } else if (isdigit((unsigned char)n) ||
                       (n == '-' && isdigit((unsigned char)line[i + 2]))) {
                char *end;
                long  num = strtol(line + i + 1, &end, 10);
                len       = (size_t)(end - (line + i));
                event     = num > 0 ? hist_get((int)num)
                                    : hist_get(g_base + g_len + 1 + (int)num);
            } else if (isalpha((unsigned char)n) || n == '_' || n == '.' ||
                       n == '/') {
                size_t k = i + 1;
                while (line[k] && !isspace((unsigned char)line[k]) &&
                       !strchr("|&;<>\"'", line[k]))
                    k++;
                size_t plen = k - (i + 1);
                for (int h = g_len - 1; h >= 0 && !event; h--)
                    if (strncmp(g_hist[h], line + i + 1, plen) == 0)
                        event = g_hist[h];
                len = k - i;
            } else {
                sb_putc(&out, '!');      /* "!" followed by space, =, etc. */
                i++;
                continue;
            }

            if (!event) {
                msh_error("%.*s: event not found", (int)len, line + i);
                sb_free(&out);
                return NULL;
            }
            sb_puts(&out, event);
            i += len;
            *changed = 1;
            continue;
        }

        sb_putc(&out, c);
        i++;
    }
    return out.buf;
}
