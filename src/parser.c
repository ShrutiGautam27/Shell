/*
 * parser.c - turn a token list into a linked list of pipelines.
 *
 *   list      := pipeline ( (';' | '&' | '&&' | '||') pipeline )* [';' | '&']
 *   pipeline  := command ( '|' command )*
 *   command   := ( WORD | redirection )+
 *   redirection := ('<' | '>' | '>>' | '2>' | '2>>') WORD | '2>&1'
 *
 * Unquoted glob patterns (*.c) are expanded here with glob(3).
 */
#include "minishell.h"

#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static command_t *cmd_new(void)
{
    command_t *c = xmalloc(sizeof *c);
    memset(c, 0, sizeof *c);
    c->cap     = 8;
    c->argv    = xmalloc(c->cap * sizeof(char *));
    c->argv[0] = NULL;
    return c;
}

static void cmd_free(command_t *c)
{
    if (!c)
        return;
    for (int i = 0; i < c->argc; i++)
        free(c->argv[i]);
    free(c->argv);
    redir_t *r = c->redirs;
    while (r) {
        redir_t *next = r->next;
        free(r->file);
        free(r);
        r = next;
    }
    free(c);
}

/* Takes ownership of arg. */
static void cmd_add_arg(command_t *c, char *arg)
{
    if (c->argc + 2 > c->cap) {
        c->cap *= 2;
        c->argv = xrealloc(c->argv, c->cap * sizeof(char *));
    }
    c->argv[c->argc++] = arg;
    c->argv[c->argc]   = NULL;
}

static void cmd_add_word(command_t *c, const token_t *t)
{
    if (t->has_glob) {
        glob_t g;
        memset(&g, 0, sizeof g);
        if (glob(t->pattern, 0, NULL, &g) == 0) {
            for (size_t i = 0; i < g.gl_pathc; i++)
                cmd_add_arg(c, xstrdup(g.gl_pathv[i]));
            globfree(&g);
            return;
        }
        globfree(&g);
        /* no match: keep the word literally, like bash */
    }
    cmd_add_arg(c, xstrdup(t->value));
}

static void cmd_add_redir(command_t *c, redir_type_t type, const char *file)
{
    redir_t *r = xmalloc(sizeof *r);
    r->type    = type;
    r->file    = file ? xstrdup(file) : NULL;
    r->next    = NULL;
    if (c->redirs_tail)
        c->redirs_tail->next = r;
    else
        c->redirs = r;
    c->redirs_tail = r;
}

static int cmd_is_empty(const command_t *c)
{
    return c->argc == 0 && c->redirs == NULL;
}

static pipeline_t *pl_new(void)
{
    pipeline_t *p = xmalloc(sizeof *p);
    memset(p, 0, sizeof *p);
    return p;
}

static void pl_add_cmd(pipeline_t *p, command_t *c)
{
    command_t **tail = &p->cmds;
    while (*tail)
        tail = &(*tail)->next;
    *tail = c;
    p->ncmds++;
}

static void pl_free(pipeline_t *p)
{
    if (!p)
        return;
    command_t *c = p->cmds;
    while (c) {
        command_t *next = c->next;
        cmd_free(c);
        c = next;
    }
    free(p);
}

void pipeline_list_free(pipeline_t *p)
{
    while (p) {
        pipeline_t *next = p->next;
        pl_free(p);
        p = next;
    }
}

static redir_type_t redir_for(tok_type_t t)
{
    switch (t) {
    case TOK_LT:      return REDIR_IN;
    case TOK_GT:      return REDIR_OUT;
    case TOK_DGT:     return REDIR_APPEND;
    case TOK_ERR_GT:  return REDIR_ERR;
    case TOK_ERR_DGT: return REDIR_ERR_APPEND;
    default:          return REDIR_ERR_TO_OUT;
    }
}

static void syntax_error(const char *near)
{
    msh_error("syntax error near unexpected token `%s'", near);
}

int parse_tokens(const token_list_t *tl, pipeline_t **out)
{
    pipeline_t *head = NULL, *tail = NULL;
    pipeline_t *p    = pl_new();
    command_t  *c    = cmd_new();

    *out = NULL;

    for (size_t i = 0; i < tl->count; i++) {
        const token_t *t = &tl->items[i];

        switch (t->type) {
        case TOK_WORD:
            cmd_add_word(c, t);
            break;

        case TOK_LT:
        case TOK_GT:
        case TOK_DGT:
        case TOK_ERR_GT:
        case TOK_ERR_DGT:
            if (i + 1 >= tl->count) {
                syntax_error("newline");
                goto fail;
            }
            if (tl->items[i + 1].type != TOK_WORD) {
                syntax_error(token_type_str(tl->items[i + 1].type));
                goto fail;
            }
            cmd_add_redir(c, redir_for(t->type), tl->items[i + 1].value);
            i++;
            break;

        case TOK_ERR_TO_OUT:
            cmd_add_redir(c, REDIR_ERR_TO_OUT, NULL);
            break;

        case TOK_PIPE:
            if (cmd_is_empty(c)) {
                syntax_error("|");
                goto fail;
            }
            pl_add_cmd(p, c);
            c = cmd_new();
            break;

        case TOK_SEMI:
        case TOK_AMP:
        case TOK_AND:
        case TOK_OR:
            if (cmd_is_empty(c)) {
                syntax_error(token_type_str(t->type));
                goto fail;
            }
            pl_add_cmd(p, c);
            c = cmd_new();
            p->background = (t->type == TOK_AMP);
            p->conn = t->type == TOK_AND ? CONN_AND
                    : t->type == TOK_OR  ? CONN_OR
                    : CONN_SEQ;
            if (tail)
                tail->next = p;
            else
                head = p;
            tail = p;
            p    = pl_new();
            break;
        }
    }

    if (!cmd_is_empty(c)) {
        pl_add_cmd(p, c);
        c = NULL;
    } else if (p->ncmds > 0) {
        syntax_error("newline");          /* trailing | */
        goto fail;
    }

    if (p->ncmds > 0) {
        p->conn = CONN_END;
        if (tail)
            tail->next = p;
        else
            head = p;
        p = NULL;
    } else if (tail && (tail->conn == CONN_AND || tail->conn == CONN_OR)) {
        syntax_error("newline");          /* trailing && or || */
        goto fail;
    }

    pl_free(p);
    cmd_free(c);
    *out = head;
    return 0;

fail:
    cmd_free(c);
    pl_free(p);
    pipeline_list_free(head);
    return -1;
}

/* Human readable form of a pipeline, used by `jobs`. */
char *pipeline_to_string(const pipeline_t *p)
{
    static const char *ops[] = { "<", ">", ">>", "2>", "2>>", "2>&1" };
    sbuf_t sb;
    sb_init(&sb);

    for (const command_t *c = p->cmds; c; c = c->next) {
        if (c != p->cmds)
            sb_puts(&sb, " | ");
        for (int i = 0; i < c->argc; i++) {
            if (i)
                sb_putc(&sb, ' ');
            sb_puts(&sb, c->argv[i]);
        }
        for (const redir_t *r = c->redirs; r; r = r->next) {
            if (sb.len)
                sb_putc(&sb, ' ');
            sb_puts(&sb, ops[r->type]);
            if (r->file) {
                sb_putc(&sb, ' ');
                sb_puts(&sb, r->file);
            }
        }
    }
    if (p->background)
        sb_puts(&sb, " &");
    return sb.buf;   /* caller frees */
}
