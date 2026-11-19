/*
 * minishell.h - shared types and declarations for MiniShell.
 *
 * Module overview
 *   lexer.c     : line  -> tokens   (quotes, escapes, $VAR, ~, globs)
 *   parser.c    : tokens -> pipelines of commands with redirections
 *   executor.c  : fork / execvp / pipes / dup2 / waitpid
 *   builtins.c  : cd, pwd, exit, history, jobs, fg, bg, export, ...
 *   jobs.c      : job table, process groups, background jobs
 *   history.c   : in-memory + on-disk history, !! / !n expansion
 *   signals.c   : SIGINT / SIGCHLD handling
 *   completion.c: tab completion (only with GNU readline)
 *   shell.c     : main(), prompt loop
 */
#ifndef MINISHELL_H
#define MINISHELL_H

#include <signal.h>
#include <stddef.h>
#include <sys/types.h>
#include <termios.h>

#define MSH_NAME      "minishell"
#define MSH_VERSION   "1.0.0"
#define MAX_JOBS      64
#define HISTORY_MAX   1000
#define HISTORY_FILE  ".minishell_history"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* ------------------------------------------------------------------ */
/* Global shell state                                                  */
/* ------------------------------------------------------------------ */
typedef struct {
    int            interactive;    /* stdin is a terminal and no script given */
    int            terminal;       /* fd of the controlling terminal */
    pid_t          pgid;           /* the shell's own process group */
    struct termios tmodes;         /* terminal modes to restore after a job */
    int            last_status;    /* value of $? */
    int            should_exit;    /* set by the exit builtin */
    int            exit_code;
    int            warned_stopped; /* "There are stopped jobs" already shown */
    int            use_readline;
} shell_t;

extern shell_t g_shell;

/* ------------------------------------------------------------------ */
/* Utilities (util.c)                                                  */
/* ------------------------------------------------------------------ */
typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
} sbuf_t;

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
void  sb_init(sbuf_t *sb);
void  sb_putc(sbuf_t *sb, char c);
void  sb_puts(sbuf_t *sb, const char *s);
char *sb_take(sbuf_t *sb);   /* returns the buffer, sb is re-initialised */
void  sb_free(sbuf_t *sb);
void  msh_error(const char *fmt, ...);
int   is_blank(const char *s);

/* ------------------------------------------------------------------ */
/* Lexer (lexer.c)                                                     */
/* ------------------------------------------------------------------ */
typedef enum {
    TOK_WORD,
    TOK_PIPE,        /* |    */
    TOK_AND,         /* &&   */
    TOK_OR,          /* ||   */
    TOK_SEMI,        /* ;    */
    TOK_AMP,         /* &    */
    TOK_LT,          /* <    */
    TOK_GT,          /* >    */
    TOK_DGT,         /* >>   */
    TOK_ERR_GT,      /* 2>   */
    TOK_ERR_DGT,     /* 2>>  */
    TOK_ERR_TO_OUT   /* 2>&1 */
} tok_type_t;

typedef struct {
    tok_type_t type;
    char      *value;    /* word text: quotes removed, variables expanded */
    char      *pattern;  /* same text with quoted glob chars escaped      */
    int        has_glob; /* contains an unquoted * ? or [                */
    size_t     pos;      /* byte offset of the token in the input line   */
} token_t;

typedef struct {
    token_t *items;
    size_t   count;
    size_t   cap;
} token_list_t;

int         lex_line(const char *line, token_list_t *out);
void        token_list_free(token_list_t *tl);
const char *token_type_str(tok_type_t t);

/* ------------------------------------------------------------------ */
/* Parser (parser.c)                                                   */
/* ------------------------------------------------------------------ */
typedef enum {
    REDIR_IN,          /* <    */
    REDIR_OUT,         /* >    */
    REDIR_APPEND,      /* >>   */
    REDIR_ERR,         /* 2>   */
    REDIR_ERR_APPEND,  /* 2>>  */
    REDIR_ERR_TO_OUT   /* 2>&1 */
} redir_type_t;

typedef struct redir {
    redir_type_t  type;
    char         *file;  /* NULL for 2>&1 */
    struct redir *next;
} redir_t;

typedef struct command {
    char          **argv;   /* NULL-terminated */
    int             argc;
    int             cap;
    redir_t        *redirs;
    redir_t        *redirs_tail;
    struct command *next;   /* next command in the same pipeline */
} command_t;

typedef enum { CONN_END, CONN_SEQ, CONN_AND, CONN_OR } conn_t;

typedef struct pipeline {
    command_t       *cmds;
    int              ncmds;
    int              background;  /* ended with & */
    conn_t           conn;        /* connector to the next pipeline */
    struct pipeline *next;
} pipeline_t;

int   parse_tokens(const token_list_t *tl, pipeline_t **out);
void  pipeline_list_free(pipeline_t *p);
char *pipeline_to_string(const pipeline_t *p);

/* ------------------------------------------------------------------ */
/* Executor (executor.c)                                               */
/* ------------------------------------------------------------------ */
int execute_pipeline(pipeline_t *p);
int apply_redirections(const redir_t *r);

/* ------------------------------------------------------------------ */
/* Built-ins (builtins.c)                                              */
/* ------------------------------------------------------------------ */
typedef int (*builtin_fn)(char **argv);

builtin_fn  builtin_lookup(const char *name);
const char *builtin_name_at(int index);   /* NULL past the end */

/* ------------------------------------------------------------------ */
/* Jobs (jobs.c)                                                       */
/* ------------------------------------------------------------------ */
typedef struct {
    pid_t pid;
    int   completed;
    int   stopped;
    int   status;     /* raw status from waitpid() */
} process_t;

typedef struct job {
    int            id;          /* the [n] shown to the user */
    unsigned long  seq;         /* creation order, used for "current job" */
    pid_t          pgid;
    process_t     *procs;
    int            nprocs;
    char          *cmd;
    int            foreground;
    int            notified;    /* user already told it stopped */
    struct termios tmodes;
    int            has_tmodes;
} job_t;

job_t *job_create(const char *cmd, int foreground);
void   job_add_process(job_t *j, pid_t pid);
void   job_remove(job_t *j);
int    job_is_completed(const job_t *j);
int    job_is_stopped(const job_t *j);
int    job_wait_foreground(job_t *j, int cont);
void   job_continue_background(job_t *j);
job_t *job_find(int id);
job_t *job_current(void);
void   jobs_reap(void);
void   jobs_notify(void);
void   jobs_print(void);
int    jobs_has_stopped(void);
void   jobs_wait_all(void);
void   jobs_cleanup(void);

/* ------------------------------------------------------------------ */
/* History (history.c)                                                 */
/* ------------------------------------------------------------------ */
void        hist_init(void);
void        hist_add(const char *line);
const char *hist_get(int number);   /* 1-based history number */
void        hist_print(int last_n); /* last_n < 0 means all */
void        hist_clear(void);
void        hist_save(void);
void        hist_free(void);
char       *hist_expand(const char *line, int *changed);

/* ------------------------------------------------------------------ */
/* Signals (signals.c)                                                 */
/* ------------------------------------------------------------------ */
extern volatile sig_atomic_t g_sigint;
extern volatile sig_atomic_t g_sigchld;
extern volatile sig_atomic_t g_at_prompt;

void signals_init(void);
void signals_child_defaults(void);

/* ------------------------------------------------------------------ */
/* Completion (completion.c, readline builds only)                     */
/* ------------------------------------------------------------------ */
void completion_init(void);

#endif /* MINISHELL_H */
