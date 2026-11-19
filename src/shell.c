/*
 * shell.c - entry point and the read / parse / execute loop.
 *
 * Usage:
 *   ./minishell              interactive shell (or read commands from a pipe)
 *   ./minishell script.msh   run the commands in a file
 *   ./minishell -c "cmd"     run one command line and exit
 */
#include "minishell.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef USE_READLINE
#include <readline/readline.h>
#endif

shell_t g_shell;

/* ------------------------------------------------------------------ */
/* Running a line                                                      */
/* ------------------------------------------------------------------ */

/* A piece of the line between ; & && || */
typedef struct {
    char  *text;
    conn_t conn;
    int    background;
} segment_t;

static void run_segment(const segment_t *s)
{
    token_list_t tl;
    pipeline_t  *p = NULL;

    if (lex_line(s->text, &tl) != 0) {
        g_shell.last_status = 2;
        return;
    }
    if (parse_tokens(&tl, &p) != 0) {
        token_list_free(&tl);
        g_shell.last_status = 2;
        return;
    }
    token_list_free(&tl);
    if (!p)
        return;               /* nothing left, e.g. only an empty $VAR */

    p->background       = s->background;
    g_shell.last_status = execute_pipeline(p);
    pipeline_list_free(p);
}

/*
 * The whole line is lexed and parsed once to report syntax errors before
 * anything runs. It is then executed one segment at a time, re-lexing each
 * segment just before it runs, so that `cd /tmp && ls *` or
 * `false; echo $?` see the effects of the commands before them.
 */
static void run_line(const char *line)
{
    token_list_t tl;
    pipeline_t  *check = NULL;

    if (lex_line(line, &tl) != 0) {
        g_shell.last_status = 2;
        return;
    }
    if (parse_tokens(&tl, &check) != 0) {
        token_list_free(&tl);
        g_shell.last_status = 2;
        return;
    }
    pipeline_list_free(check);

    segment_t *segs  = xmalloc((tl.count + 1) * sizeof *segs);
    size_t     nseg  = 0;
    size_t     start = 0;

    for (size_t i = 0; i < tl.count; i++) {
        tok_type_t t = tl.items[i].type;
        if (t != TOK_SEMI && t != TOK_AMP && t != TOK_AND && t != TOK_OR)
            continue;
        segs[nseg].text       = xstrndup(line + start, tl.items[i].pos - start);
        segs[nseg].background = (t == TOK_AMP);
        segs[nseg].conn       = t == TOK_AND ? CONN_AND
                              : t == TOK_OR  ? CONN_OR
                              : CONN_SEQ;
        nseg++;
        start = tl.items[i].pos + ((t == TOK_AND || t == TOK_OR) ? 2 : 1);
    }
    if (!is_blank(line + start)) {
        segs[nseg].text       = xstrdup(line + start);
        segs[nseg].background = 0;
        segs[nseg].conn       = CONN_END;
        nseg++;
    }
    token_list_free(&tl);

    size_t i = 0;
    while (i < nseg && !g_shell.should_exit) {
        run_segment(&segs[i]);
        conn_t conn = segs[i].conn;
        i++;
        /* a && b : skip b if a failed;  a || b : skip b if a succeeded */
        while (i < nseg &&
               ((conn == CONN_AND && g_shell.last_status != 0) ||
                (conn == CONN_OR  && g_shell.last_status == 0))) {
            conn = segs[i].conn;
            i++;
        }
    }

    for (size_t k = 0; k < nseg; k++)
        free(segs[k].text);
    free(segs);
}

static void process_line(const char *raw, int use_history)
{
    char       *expanded = NULL;
    const char *line     = raw;

    if (is_blank(raw))
        return;

    if (use_history) {
        int changed = 0;
        expanded    = hist_expand(raw, &changed);
        if (!expanded) {
            g_shell.last_status = 1;
            return;
        }
        if (changed) {
            printf("%s\n", expanded);   /* show what !! turned into */
            fflush(stdout);
        }
        hist_add(expanded);
        line = expanded;
    }

    run_line(line);
    free(expanded);
}

/* ------------------------------------------------------------------ */
/* Prompt and input                                                    */
/* ------------------------------------------------------------------ */

#ifdef USE_READLINE
#define RL_S "\001"   /* tell readline the escape codes take no space */
#define RL_E "\002"
#else
#define RL_S ""
#define RL_E ""
#endif

#define COLOR(code) RL_S "\033[" code "m" RL_E

static void build_prompt(char *buf, size_t n)
{
    char cwd[PATH_MAX];
    char shown[PATH_MAX + 2];

    if (!getcwd(cwd, sizeof cwd))
        snprintf(cwd, sizeof cwd, "?");

    const char *home = getenv("HOME");
    size_t      hl   = home ? strlen(home) : 0;
    if (hl > 1 && strncmp(cwd, home, hl) == 0 &&
        (cwd[hl] == '/' || cwd[hl] == '\0'))
        snprintf(shown, sizeof shown, "~%s", cwd + hl);
    else
        snprintf(shown, sizeof shown, "%s", cwd);

    if (g_shell.last_status == 0)
        snprintf(buf, n,
                 COLOR("1;32") "minishell" COLOR("0") ":"
                 COLOR("1;34") "%s" COLOR("0") "$ ",
                 shown);
    else
        snprintf(buf, n,
                 COLOR("1;32") "minishell" COLOR("0") ":"
                 COLOR("1;34") "%s" COLOR("0")
                 COLOR("1;31") " [%d]" COLOR("0") "$ ",
                 shown, g_shell.last_status);
}

/* Returns a malloc'd line without the trailing newline, or NULL. */
static char *read_input(const char *prompt, FILE *in)
{
#ifdef USE_READLINE
    if (g_shell.use_readline) {
        g_at_prompt = 1;
        char *l     = readline(prompt);
        g_at_prompt = 0;
        return l;
    }
#endif
    if (g_shell.interactive) {
        fputs(prompt, stdout);
        fflush(stdout);
    }

    char   *line = NULL;
    size_t  cap  = 0;
    g_at_prompt  = 1;
    ssize_t n    = getline(&line, &cap, in);
    g_at_prompt  = 0;

    if (n < 0) {
        free(line);
        return NULL;
    }
    if (n > 0 && line[n - 1] == '\n')
        line[n - 1] = '\0';
    return line;
}

/* ------------------------------------------------------------------ */
/* Start-up and shut-down                                              */
/* ------------------------------------------------------------------ */

static void shell_init(int script_mode)
{
    memset(&g_shell, 0, sizeof g_shell);
    g_shell.terminal    = STDIN_FILENO;
    g_shell.interactive = !script_mode && isatty(STDIN_FILENO);

    if (g_shell.interactive) {
        /* Wait until we are in the foreground before taking the terminal. */
        pid_t pg;
        while (tcgetpgrp(g_shell.terminal) != (pg = getpgrp()))
            kill(-pg, SIGTTIN);
    }

    signals_init();

    if (g_shell.interactive) {
        /* Put the shell in its own process group and grab the terminal. */
        g_shell.pgid = getpid();
        if (getpgrp() != g_shell.pgid && setpgid(g_shell.pgid, g_shell.pgid) < 0) {
            msh_error("setpgid: %s", strerror(errno));
            exit(1);
        }
        tcsetpgrp(g_shell.terminal, g_shell.pgid);
        tcgetattr(g_shell.terminal, &g_shell.tmodes);
    }

#ifdef USE_READLINE
    g_shell.use_readline = g_shell.interactive;
    rl_catch_signals     = 0;   /* our SIGINT handler does the work */
    completion_init();
#endif

    hist_init();
}

static void shell_cleanup(void)
{
    hist_save();
    hist_free();
    jobs_cleanup();
}

static void usage(void)
{
    printf("Usage: %s [script-file | -c \"command\"]\n"
           "Run without arguments for an interactive shell; type `help` inside.\n",
           MSH_NAME);
}

int main(int argc, char **argv)
{
    FILE *in     = stdin;
    int   script = 0;

    if (argc >= 2) {
        if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
            usage();
            return 0;
        }
        if (strcmp(argv[1], "--version") == 0) {
            printf("MiniShell %s\n", MSH_VERSION);
            return 0;
        }
        if (strcmp(argv[1], "-c") == 0) {
            if (argc < 3) {
                msh_error("-c: option requires an argument");
                return 2;
            }
            shell_init(1);
            process_line(argv[2], 0);
            int code = g_shell.should_exit ? g_shell.exit_code
                                           : g_shell.last_status;
            shell_cleanup();
            return code;
        }
        in = fopen(argv[1], "r");
        if (!in) {
            msh_error("%s: %s", argv[1], strerror(errno));
            return 127;
        }
        script = 1;
    }

    shell_init(script);

    if (g_shell.interactive)
        printf("MiniShell %s - type `help` for commands, Ctrl+D to exit.\n",
               MSH_VERSION);

    for (;;) {
        jobs_reap();
        jobs_notify();

        char prompt[PATH_MAX + 128];
        build_prompt(prompt, sizeof prompt);

        char *line = read_input(prompt, in);
        if (!line) {
            if (g_sigint && !feof(in)) {
                /* Ctrl+C at the prompt: start over on a fresh line */
                g_sigint = 0;
                clearerr(in);
                if (!g_shell.use_readline)
                    fputc('\n', stdout);
                g_shell.last_status = 130;
                continue;
            }
            if (g_shell.interactive)
                fprintf(stderr, "exit\n");     /* Ctrl+D */
            break;
        }
        g_sigint = 0;

        process_line(line, 1);
        free(line);

        if (g_shell.should_exit)
            break;
    }

    int code = g_shell.should_exit ? g_shell.exit_code : g_shell.last_status;
    shell_cleanup();
    if (in != stdin)
        fclose(in);
    return code;
}
