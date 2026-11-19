/*
 * executor.c - run a parsed pipeline.
 *
 *   - A single built-in (cd, exit, export, ...) without '&' runs inside the
 *     shell process so it can change the shell's own state. Its redirections
 *     are applied temporarily and then undone.
 *   - Everything else is forked: one child per command, connected by pipes.
 *     In interactive mode every pipeline gets its own process group so that
 *     Ctrl+C / Ctrl+Z reach the job and not the shell.
 */
#include "minishell.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int apply_redirections(const redir_t *r)
{
    for (; r; r = r->next) {
        int fd = -1, target = STDOUT_FILENO;

        switch (r->type) {
        case REDIR_IN:
            fd = open(r->file, O_RDONLY);
            target = STDIN_FILENO;
            break;
        case REDIR_OUT:
            fd = open(r->file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            break;
        case REDIR_APPEND:
            fd = open(r->file, O_WRONLY | O_CREAT | O_APPEND, 0644);
            break;
        case REDIR_ERR:
            fd = open(r->file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            target = STDERR_FILENO;
            break;
        case REDIR_ERR_APPEND:
            fd = open(r->file, O_WRONLY | O_CREAT | O_APPEND, 0644);
            target = STDERR_FILENO;
            break;
        case REDIR_ERR_TO_OUT:
            if (dup2(STDOUT_FILENO, STDERR_FILENO) < 0) {
                msh_error("dup2: %s", strerror(errno));
                return -1;
            }
            continue;
        }

        if (fd < 0) {
            msh_error("%s: %s", r->file, strerror(errno));
            return -1;
        }
        if (fd != target) {
            if (dup2(fd, target) < 0) {
                msh_error("dup2: %s", strerror(errno));
                close(fd);
                return -1;
            }
            close(fd);
        }
    }
    return 0;
}

/* Run a built-in (or a redirection-only command) in the shell process. */
static int run_in_parent(command_t *c)
{
    int saved[3];
    int status;

    fflush(stdout);
    fflush(stderr);
    for (int k = 0; k < 3; k++)
        saved[k] = dup(k);

    if (apply_redirections(c->redirs) != 0)
        status = 1;
    else if (c->argc == 0)
        status = 0;
    else
        status = builtin_lookup(c->argv[0])(c->argv);

    fflush(stdout);
    fflush(stderr);
    for (int k = 0; k < 3; k++) {
        if (saved[k] >= 0) {
            dup2(saved[k], k);
            close(saved[k]);
        }
    }
    return status;
}

/* Runs in the forked child. Never returns. */
static void child_exec(command_t *c, int in_fd, int out_fd, int close_fd,
                       pid_t pgid, int foreground)
{
    if (g_shell.interactive) {
        pid_t pid = getpid();
        if (pgid == 0)
            pgid = pid;
        setpgid(pid, pgid);
        if (foreground)
            tcsetpgrp(g_shell.terminal, pgid);
    }
    signals_child_defaults();

    if (close_fd >= 0)
        close(close_fd);

    if (in_fd != STDIN_FILENO) {
        dup2(in_fd, STDIN_FILENO);
        close(in_fd);
    } else if (!foreground && !g_shell.interactive) {
        /* Without job control a background job must not steal our input. */
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
    }
    if (out_fd != STDOUT_FILENO) {
        dup2(out_fd, STDOUT_FILENO);
        close(out_fd);
    }

    if (apply_redirections(c->redirs) != 0)
        _exit(1);
    if (c->argc == 0)
        _exit(0);

    builtin_fn bf = builtin_lookup(c->argv[0]);
    if (bf) {
        int st = bf(c->argv);
        fflush(stdout);
        fflush(stderr);
        _exit(st);
    }

    execvp(c->argv[0], c->argv);

    int err = errno;
    if (err == ENOENT)
        msh_error("%s: command not found", c->argv[0]);
    else
        msh_error("%s: %s", c->argv[0], strerror(err));
    _exit(err == ENOENT ? 127 : 126);
}

static int launch_pipeline(pipeline_t *p)
{
    int    fg   = !p->background;
    char  *text = pipeline_to_string(p);
    job_t *j    = job_create(text, fg);
    free(text);
    if (!j)
        return 1;

    int in_fd = STDIN_FILENO;

    fflush(stdout);
    fflush(stderr);

    for (command_t *c = p->cmds; c; c = c->next) {
        int pfd[2] = { -1, -1 };

        if (c->next && pipe(pfd) < 0) {
            msh_error("pipe: %s", strerror(errno));
            break;
        }

        pid_t pid = fork();
        if (pid < 0) {
            msh_error("fork: %s", strerror(errno));
            if (pfd[0] >= 0) {
                close(pfd[0]);
                close(pfd[1]);
            }
            break;
        }
        if (pid == 0)
            child_exec(c, in_fd, c->next ? pfd[1] : STDOUT_FILENO, pfd[0],
                       j->pgid, fg);

        /* parent */
        job_add_process(j, pid);
        if (j->pgid == 0)
            j->pgid = pid;
        if (g_shell.interactive)
            setpgid(pid, j->pgid);   /* also done in the child: avoids a race */

        if (in_fd != STDIN_FILENO)
            close(in_fd);
        if (pfd[1] >= 0)
            close(pfd[1]);
        in_fd = pfd[0] >= 0 ? pfd[0] : STDIN_FILENO;
    }
    if (in_fd != STDIN_FILENO)
        close(in_fd);

    if (j->nprocs == 0) {
        job_remove(j);
        return 1;
    }

    if (fg)
        return job_wait_foreground(j, 0);

    if (g_shell.interactive)
        printf("[%d] %ld\n", j->id, (long)j->procs[j->nprocs - 1].pid);
    return 0;
}

int execute_pipeline(pipeline_t *p)
{
    if (p->ncmds == 1 && !p->background) {
        command_t *c = p->cmds;
        if (c->argc == 0 || builtin_lookup(c->argv[0]))
            return run_in_parent(c);
    }
    return launch_pipeline(p);
}
