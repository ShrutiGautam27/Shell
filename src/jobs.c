/*
 * jobs.c - job table and job control.
 *
 * Every pipeline that is forked becomes a job. Foreground jobs are waited
 * for immediately; background jobs (cmd &) and stopped jobs (Ctrl+Z) stay in
 * the table until they finish. Finished children are reaped by jobs_reap(),
 * which the main loop calls before each prompt (after SIGCHLD), so no
 * zombie processes are left behind.
 */
#include "minishell.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static job_t        *g_jobs[MAX_JOBS];
static unsigned long g_job_seq;

job_t *job_create(const char *cmd, int foreground)
{
    for (int slot = 0; slot < MAX_JOBS; slot++) {
        if (!g_jobs[slot]) {
            job_t *j = xmalloc(sizeof *j);
            memset(j, 0, sizeof *j);
            j->id         = slot + 1;
            j->seq        = ++g_job_seq;
            j->cmd        = xstrdup(cmd);
            j->foreground = foreground;
            g_jobs[slot]  = j;
            return j;
        }
    }
    msh_error("too many jobs (max %d)", MAX_JOBS);
    return NULL;
}

void job_add_process(job_t *j, pid_t pid)
{
    j->procs = xrealloc(j->procs, (size_t)(j->nprocs + 1) * sizeof(process_t));
    j->procs[j->nprocs].pid       = pid;
    j->procs[j->nprocs].completed = 0;
    j->procs[j->nprocs].stopped   = 0;
    j->procs[j->nprocs].status    = 0;
    j->nprocs++;
}

void job_remove(job_t *j)
{
    if (!j)
        return;
    g_jobs[j->id - 1] = NULL;
    free(j->procs);
    free(j->cmd);
    free(j);
}

job_t *job_find(int id)
{
    if (id < 1 || id > MAX_JOBS)
        return NULL;
    return g_jobs[id - 1];
}

/* The most recently created job: the default for fg / bg. */
job_t *job_current(void)
{
    job_t *best = NULL;
    for (int i = 0; i < MAX_JOBS; i++)
        if (g_jobs[i] && (!best || g_jobs[i]->seq > best->seq))
            best = g_jobs[i];
    return best;
}

int job_is_completed(const job_t *j)
{
    for (int i = 0; i < j->nprocs; i++)
        if (!j->procs[i].completed)
            return 0;
    return 1;
}

int job_is_stopped(const job_t *j)
{
    int any_stopped = 0;
    for (int i = 0; i < j->nprocs; i++) {
        if (!j->procs[i].completed && !j->procs[i].stopped)
            return 0;
        if (j->procs[i].stopped)
            any_stopped = 1;
    }
    return any_stopped;
}

static void update_process(process_t *p, int status)
{
    p->status = status;
    if (WIFSTOPPED(status)) {
        p->stopped = 1;
    }
#ifdef WIFCONTINUED
    else if (WIFCONTINUED(status)) {
        p->stopped = 0;
    }
#endif
    else {
        p->completed = 1;
        p->stopped   = 0;
    }
}

static process_t *find_process(pid_t pid)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        job_t *j = g_jobs[i];
        if (!j)
            continue;
        for (int k = 0; k < j->nprocs; k++)
            if (j->procs[k].pid == pid)
                return &j->procs[k];
    }
    return NULL;
}

static void job_signal(job_t *j, int sig)
{
    if (g_shell.interactive && j->pgid > 0) {
        kill(-j->pgid, sig);
        return;
    }
    for (int i = 0; i < j->nprocs; i++)
        if (!j->procs[i].completed)
            kill(j->procs[i].pid, sig);
}

/* Reap every child that changed state, without blocking. */
void jobs_reap(void)
{
    int   status;
    pid_t pid;
    int   flags = WNOHANG | WUNTRACED;
#ifdef WCONTINUED
    flags |= WCONTINUED;
#endif

    g_sigchld = 0;
    while ((pid = waitpid(-1, &status, flags)) > 0) {
        process_t *p = find_process(pid);
        if (p)
            update_process(p, status);
    }
}

/* Block until every process of j has finished or stopped. */
static void wait_for_job(job_t *j)
{
    for (int i = 0; i < j->nprocs; i++) {
        process_t *p = &j->procs[i];
        while (!p->completed && !p->stopped) {
            int   status;
            pid_t r = waitpid(p->pid, &status, WUNTRACED);
            if (r < 0) {
                if (errno == EINTR)
                    continue;
                p->completed = 1;   /* already reaped elsewhere */
                break;
            }
            update_process(p, status);
        }
    }
}

static void describe(const job_t *j, char *buf, size_t n)
{
    if (job_is_completed(j)) {
        int st = j->procs[j->nprocs - 1].status;
        if (WIFEXITED(st)) {
            if (WEXITSTATUS(st) == 0)
                snprintf(buf, n, "Done");
            else
                snprintf(buf, n, "Exit %d", WEXITSTATUS(st));
        } else if (WIFSIGNALED(st)) {
            snprintf(buf, n, "%s", strsignal(WTERMSIG(st)));
        } else {
            snprintf(buf, n, "Done");
        }
    } else if (job_is_stopped(j)) {
        snprintf(buf, n, "Stopped");
    } else {
        snprintf(buf, n, "Running");
    }
}

static void print_job(const job_t *j, FILE *out)
{
    char state[64];
    describe(j, state, sizeof state);
    fprintf(out, "[%d]%c  %-22s %s\n", j->id,
            j == job_current() ? '+' : ' ', state, j->cmd);
}

/* Tell the user about finished / stopped background jobs. */
void jobs_notify(void)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        job_t *j = g_jobs[i];
        if (!j)
            continue;
        if (job_is_completed(j)) {
            if (!j->foreground && g_shell.interactive)
                print_job(j, stdout);
            job_remove(j);
        } else if (job_is_stopped(j) && !j->notified) {
            if (g_shell.interactive)
                print_job(j, stderr);
            j->notified = 1;
        }
    }
    fflush(stdout);
}

/* `jobs` builtin */
void jobs_print(void)
{
    jobs_reap();
    for (int i = 0; i < MAX_JOBS; i++) {
        job_t *j = g_jobs[i];
        if (!j)
            continue;
        print_job(j, stdout);
        if (job_is_completed(j))
            job_remove(j);
        else if (job_is_stopped(j))
            j->notified = 1;
    }
}

/*
 * Put job j in the foreground (giving it the terminal), optionally send it
 * SIGCONT, and wait for it. Returns the exit status for $?.
 * If the job finishes it is removed from the table (j is freed).
 */
int job_wait_foreground(job_t *j, int cont)
{
    j->foreground = 1;
    j->notified   = 0;

    if (g_shell.interactive)
        tcsetpgrp(g_shell.terminal, j->pgid);

    if (cont) {
        if (g_shell.interactive && j->has_tmodes)
            tcsetattr(g_shell.terminal, TCSADRAIN, &j->tmodes);
        for (int i = 0; i < j->nprocs; i++)
            j->procs[i].stopped = 0;
        job_signal(j, SIGCONT);
    }

    wait_for_job(j);

    if (g_shell.interactive) {
        tcsetpgrp(g_shell.terminal, g_shell.pgid);
        if (tcgetattr(g_shell.terminal, &j->tmodes) == 0)
            j->has_tmodes = 1;
        tcsetattr(g_shell.terminal, TCSADRAIN, &g_shell.tmodes);
    }

    if (job_is_stopped(j)) {
        int sig = SIGTSTP;
        for (int i = 0; i < j->nprocs; i++)
            if (j->procs[i].stopped && WIFSTOPPED(j->procs[i].status))
                sig = WSTOPSIG(j->procs[i].status);
        j->foreground = 0;
        j->notified   = 1;
        fprintf(stderr, "\n[%d]+  %-22s %s\n", j->id, "Stopped", j->cmd);
        return 128 + sig;
    }

    int st = j->procs[j->nprocs - 1].status;
    int result;
    if (WIFEXITED(st)) {
        result = WEXITSTATUS(st);
    } else if (WIFSIGNALED(st)) {
        int sig = WTERMSIG(st);
        result  = 128 + sig;
        if (sig == SIGINT) {
            fputc('\n', stdout);           /* move past the ^C */
        } else if (sig != SIGPIPE) {
            fprintf(stderr, "%s", strsignal(sig));
#ifdef WCOREDUMP
            if (WCOREDUMP(st))
                fprintf(stderr, " (core dumped)");
#endif
            fputc('\n', stderr);
        }
    } else {
        result = 0;
    }
    job_remove(j);
    return result;
}

void job_continue_background(job_t *j)
{
    for (int i = 0; i < j->nprocs; i++)
        j->procs[i].stopped = 0;
    j->foreground = 0;
    j->notified   = 0;
    job_signal(j, SIGCONT);
}

int jobs_has_stopped(void)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (g_jobs[i] && job_is_stopped(g_jobs[i]))
            return 1;
    return 0;
}

/* `wait` builtin: block until all running background jobs finish. */
void jobs_wait_all(void)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (g_jobs[i] && !job_is_stopped(g_jobs[i]))
            wait_for_job(g_jobs[i]);
}

/* Called on exit: hang up interactive jobs and free the table. */
void jobs_cleanup(void)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        job_t *j = g_jobs[i];
        if (!j)
            continue;
        if (g_shell.interactive && !job_is_completed(j)) {
            job_signal(j, SIGHUP);
            if (job_is_stopped(j))
                job_signal(j, SIGCONT);
        }
        job_remove(j);
    }
}
