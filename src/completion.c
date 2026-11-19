/*
 * completion.c - Tab completion through GNU readline.
 *
 *   first word of a command -> built-ins + executables found in $PATH
 *   any other word          -> file names (readline's default)
 *
 * Arrow-key history comes from readline itself (see hist_add()).
 * Without readline this file compiles to an empty stub.
 */
#include "minishell.h"

#ifdef USE_READLINE

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <readline/readline.h>

static char **g_cands;
static size_t g_ncand, g_capcand, g_next;

static void cands_clear(void)
{
    for (size_t i = 0; i < g_ncand; i++)
        free(g_cands[i]);
    g_ncand = 0;
    g_next  = 0;
}

static void cands_add(const char *s)
{
    for (size_t i = 0; i < g_ncand; i++)
        if (strcmp(g_cands[i], s) == 0)
            return;
    if (g_ncand == g_capcand) {
        g_capcand = g_capcand ? g_capcand * 2 : 64;
        g_cands   = xrealloc(g_cands, g_capcand * sizeof(char *));
    }
    g_cands[g_ncand++] = xstrdup(s);
}

static void collect_path(const char *text, size_t tlen)
{
    const char *env = getenv("PATH");
    if (!env)
        return;
    char *path = xstrdup(env);
    char *save = NULL;

    for (char *dir = strtok_r(path, ":", &save); dir;
         dir = strtok_r(NULL, ":", &save)) {
        DIR *d = opendir(*dir ? dir : ".");
        if (!d)
            continue;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.' || strncmp(e->d_name, text, tlen) != 0)
                continue;
            char        full[PATH_MAX];
            struct stat st;
            snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
            if (stat(full, &st) == 0 && S_ISREG(st.st_mode) &&
                access(full, X_OK) == 0)
                cands_add(e->d_name);
        }
        closedir(d);
    }
    free(path);
}

static char *command_generator(const char *text, int state)
{
    if (state == 0) {
        size_t tlen = strlen(text);
        cands_clear();
        for (int i = 0; builtin_name_at(i); i++)
            if (strncmp(builtin_name_at(i), text, tlen) == 0)
                cands_add(builtin_name_at(i));
        collect_path(text, tlen);
    }
    if (g_next < g_ncand)
        return strdup(g_cands[g_next++]);   /* readline frees it */
    return NULL;
}

static char **msh_completion(const char *text, int start, int end)
{
    (void)end;
    int i = start - 1;
    while (i >= 0 && isspace((unsigned char)rl_line_buffer[i]))
        i--;
    int command_position = (i < 0) || strchr("|;&", rl_line_buffer[i]);

    if (command_position && !strchr(text, '/'))
        return rl_completion_matches(text, command_generator);
    return NULL;   /* fall back to file-name completion */
}

void completion_init(void)
{
    rl_attempted_completion_function = msh_completion;
}

#else  /* !USE_READLINE */

void completion_init(void) { }

#endif
