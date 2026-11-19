/*
 * signals.c - signal handling.
 *
 * SIGINT  (Ctrl+C): the shell never dies. At the prompt the current line is
 *                   discarded and a fresh prompt is shown. A running
 *                   foreground job receives the signal instead (it owns the
 *                   terminal's process group).
 * SIGCHLD         : only sets a flag; children are reaped in jobs_reap(),
 *                   called from the main loop, so there are no zombies and no
 *                   unsafe work inside the handler.
 * SIGTSTP/SIGTTIN/SIGTTOU/SIGQUIT are ignored by an interactive shell.
 * Children restore all of them to the default before execvp().
 */
#include "minishell.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifdef USE_READLINE
#include <readline/readline.h>
#endif

volatile sig_atomic_t g_sigint    = 0;
volatile sig_atomic_t g_sigchld   = 0;
volatile sig_atomic_t g_at_prompt = 0;

static void on_sigint(int sig)
{
    (void)sig;
    g_sigint = 1;
#ifdef USE_READLINE
    if (g_at_prompt && g_shell.use_readline) {
        /* throw away the half-typed line and redraw the prompt */
        if (write(STDOUT_FILENO, "\n", 1) < 0) { /* nothing to do */ }
        rl_on_new_line();
        rl_replace_line("", 0);
        rl_redisplay();
    }
#endif
}

static void on_sigchld(int sig)
{
    (void)sig;
    g_sigchld = 1;
}

void signals_init(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);

    /* No SA_RESTART: Ctrl+C must interrupt the blocking read at the prompt. */
    sa.sa_handler = on_sigint;
    sa.sa_flags   = 0;
    sigaction(SIGINT, &sa, NULL);

    sa.sa_handler = on_sigchld;
    sa.sa_flags   = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);

    if (g_shell.interactive) {
        signal(SIGQUIT, SIG_IGN);
        signal(SIGTSTP, SIG_IGN);
        signal(SIGTTIN, SIG_IGN);
        signal(SIGTTOU, SIG_IGN);
    }
}

void signals_child_defaults(void)
{
    signal(SIGINT,  SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGTSTP, SIG_DFL);
    signal(SIGTTIN, SIG_DFL);
    signal(SIGTTOU, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
}
