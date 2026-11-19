/*
 * builtins.c - commands that run inside the shell process.
 *
 * cd, pwd, exit and export/unset must be built in because they change the
 * shell's own state (a child process cannot change its parent's directory).
 */
#include "minishell.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char **environ;

static int bi_help(char **argv);

static int bi_cd(char **argv)
{
    const char *target;
    int         print_dir = 0;

    if (argv[1] && argv[2]) {
        msh_error("cd: too many arguments");
        return 1;
    }
    if (!argv[1]) {
        target = getenv("HOME");
        if (!target) {
            msh_error("cd: HOME not set");
            return 1;
        }
    } else if (strcmp(argv[1], "-") == 0) {
        target = getenv("OLDPWD");
        if (!target) {
            msh_error("cd: OLDPWD not set");
            return 1;
        }
        print_dir = 1;
    } else {
        target = argv[1];
    }

    char *old = getcwd(NULL, 0);
    if (chdir(target) != 0) {
        msh_error("cd: %s: %s", target, strerror(errno));
        free(old);
        return 1;
    }
    if (old)
        setenv("OLDPWD", old, 1);
    free(old);

    char *cwd = getcwd(NULL, 0);
    if (cwd) {
        setenv("PWD", cwd, 1);
        if (print_dir)
            printf("%s\n", cwd);
        free(cwd);
    }
    return 0;
}

static int bi_pwd(char **argv)
{
    (void)argv;
    char *cwd = getcwd(NULL, 0);
    if (!cwd) {
        msh_error("pwd: %s", strerror(errno));
        return 1;
    }
    printf("%s\n", cwd);
    free(cwd);
    return 0;
}

static int bi_exit(char **argv)
{
    int code = g_shell.last_status;

    if (argv[1]) {
        char *end;
        long  v = strtol(argv[1], &end, 10);
        if (argv[1][0] == '\0' || *end) {
            msh_error("exit: %s: numeric argument required", argv[1]);
            code = 2;
        } else {
            if (argv[2]) {
                msh_error("exit: too many arguments");
                return 1;
            }
            code = (int)(v & 0xff);
        }
    }

    if (g_shell.interactive && jobs_has_stopped() && !g_shell.warned_stopped) {
        fprintf(stderr, "There are stopped jobs.\n");
        g_shell.warned_stopped = 1;
        return 1;
    }
    if (g_shell.interactive)
        fprintf(stderr, "exit\n");
    g_shell.should_exit = 1;
    g_shell.exit_code   = code;
    return code;
}

static int bi_history(char **argv)
{
    if (argv[1] && strcmp(argv[1], "-c") == 0) {
        hist_clear();
        return 0;
    }
    int n = -1;
    if (argv[1]) {
        char *end;
        n = (int)strtol(argv[1], &end, 10);
        if (argv[1][0] == '\0' || *end || n < 0) {
            msh_error("history: %s: numeric argument required", argv[1]);
            return 1;
        }
    }
    hist_print(n);
    return 0;
}

static int bi_echo(char **argv)
{
    int i = 1, newline = 1;
    while (argv[i] && strcmp(argv[i], "-n") == 0) {
        newline = 0;
        i++;
    }
    for (; argv[i]; i++) {
        fputs(argv[i], stdout);
        if (argv[i + 1])
            fputc(' ', stdout);
    }
    if (newline)
        fputc('\n', stdout);
    return 0;
}

static int valid_name(const char *s)
{
    if (!*s || !(isalpha((unsigned char)*s) || *s == '_'))
        return 0;
    for (s++; *s; s++)
        if (!(isalnum((unsigned char)*s) || *s == '_'))
            return 0;
    return 1;
}

static int bi_export(char **argv)
{
    if (!argv[1]) {
        for (char **e = environ; *e; e++)
            printf("declare -x %s\n", *e);
        return 0;
    }
    int rc = 0;
    for (int i = 1; argv[i]; i++) {
        char *eq   = strchr(argv[i], '=');
        char *name = eq ? xstrndup(argv[i], (size_t)(eq - argv[i]))
                        : xstrdup(argv[i]);
        if (!valid_name(name)) {
            msh_error("export: `%s': not a valid identifier", argv[i]);
            rc = 1;
        } else if (eq) {
            setenv(name, eq + 1, 1);
        }
        /* `export NAME` alone: every variable is already exported here */
        free(name);
    }
    return rc;
}

static int bi_unset(char **argv)
{
    int rc = 0;
    for (int i = 1; argv[i]; i++) {
        if (!valid_name(argv[i])) {
            msh_error("unset: `%s': not a valid identifier", argv[i]);
            rc = 1;
        } else {
            unsetenv(argv[i]);
        }
    }
    return rc;
}

static int bi_jobs(char **argv)
{
    (void)argv;
    jobs_print();
    return 0;
}

/* Accepts "", "%n" or "n". */
static job_t *job_from_arg(const char *who, const char *arg)
{
    if (!arg) {
        job_t *j = job_current();
        if (!j)
            msh_error("%s: current: no such job", who);
        return j;
    }
    const char *s = arg[0] == '%' ? arg + 1 : arg;
    char       *end;
    long        id = strtol(s, &end, 10);
    job_t      *j  = (*s && !*end) ? job_find((int)id) : NULL;
    if (!j)
        msh_error("%s: %s: no such job", who, arg);
    return j;
}

static int bi_fg(char **argv)
{
    jobs_reap();
    job_t *j = job_from_arg("fg", argv[1]);
    if (!j)
        return 1;
    printf("%s\n", j->cmd);
    fflush(stdout);
    return job_wait_foreground(j, 1);
}

static int bi_bg(char **argv)
{
    jobs_reap();
    job_t *j = job_from_arg("bg", argv[1]);
    if (!j)
        return 1;
    if (!job_is_stopped(j)) {
        msh_error("bg: job %d already in background", j->id);
        return 0;
    }
    job_continue_background(j);
    printf("[%d]+ %s &\n", j->id, j->cmd);
    return 0;
}

static int bi_wait(char **argv)
{
    (void)argv;
    jobs_wait_all();
    return 0;
}

typedef struct {
    const char *name;
    builtin_fn  fn;
    const char *usage;
} builtin_t;

static const builtin_t BUILTINS[] = {
    { "cd",      bi_cd,      "cd [dir | - | ~]     change directory"            },
    { "pwd",     bi_pwd,     "pwd                  print working directory"     },
    { "echo",    bi_echo,    "echo [-n] [args...]  print arguments"             },
    { "exit",    bi_exit,    "exit [n]             leave the shell"             },
    { "history", bi_history, "history [n] | -c     show / clear history"        },
    { "export",  bi_export,  "export NAME=value    set an environment variable" },
    { "unset",   bi_unset,   "unset NAME...        remove variables"            },
    { "jobs",    bi_jobs,    "jobs                 list background jobs"        },
    { "fg",      bi_fg,      "fg [%n]              bring a job to foreground"   },
    { "bg",      bi_bg,      "bg [%n]              resume a stopped job"        },
    { "wait",    bi_wait,    "wait                 wait for background jobs"    },
    { "help",    bi_help,    "help                 show this help"              },
    { NULL, NULL, NULL }
};

static int bi_help(char **argv)
{
    (void)argv;
    printf("MiniShell %s - a small Unix shell written in C\n\n", MSH_VERSION);
    printf("Built-in commands:\n");
    for (int i = 0; BUILTINS[i].name; i++)
        printf("  %s\n", BUILTINS[i].usage);
    printf("\nSyntax:\n"
           "  cmd1 | cmd2 | cmd3     pipes\n"
           "  < file  > file  >> file  2> file  2>> file  2>&1\n"
           "  cmd &                  run in background (jobs / fg / bg)\n"
           "  a ; b   a && b   a || b\n"
           "  $VAR ${VAR} $? $$ ~    expansions\n"
           "  'single' \"double\" \\x  quoting\n"
           "  *.c  file?.txt         wildcards\n"
           "  !!  !n  !-n  !prefix   history expansion\n"
           "  Ctrl+C interrupts the running command, Ctrl+Z stops it,\n"
           "  Ctrl+D exits.\n");
    return 0;
}

builtin_fn builtin_lookup(const char *name)
{
    for (int i = 0; BUILTINS[i].name; i++)
        if (strcmp(BUILTINS[i].name, name) == 0)
            return BUILTINS[i].fn;
    return NULL;
}

const char *builtin_name_at(int index)
{
    int n = (int)(sizeof BUILTINS / sizeof BUILTINS[0]) - 1;
    return (index >= 0 && index < n) ? BUILTINS[index].name : NULL;
}
