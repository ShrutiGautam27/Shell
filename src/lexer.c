/*
 * lexer.c - split an input line into tokens.
 *
 * Handles:
 *   - whitespace separation and the operators | || & && ; < > >> 2> 2>> 2>&1
 *   - 'single quotes'   (everything literal)
 *   - "double quotes"   ($VAR expanded, \" \\ \$ escapes)
 *   - backslash escapes outside quotes
 *   - $VAR, ${VAR}, $? (last exit status), $$ (shell pid)
 *   - ~ and ~/path at the start of a word
 *   - # comments
 *
 * For every word two strings are built:
 *   value   - the final text
 *   pattern - the text with quoted/expanded glob characters escaped, so that
 *             "*.c" stays literal while *.c is expanded by glob() in the parser.
 */
#include "minishell.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    sbuf_t val;
    sbuf_t pat;
    int    in_word;   /* a word is being built */
    int    has_glob;  /* unquoted * ? [ seen */
    int    quoted;    /* any quoting used (keeps "" as an empty argument) */
} word_t;

static void word_init(word_t *w)
{
    sb_init(&w->val);
    sb_init(&w->pat);
    w->in_word = w->has_glob = w->quoted = 0;
}

static void word_free(word_t *w)
{
    sb_free(&w->val);
    sb_free(&w->pat);
}

static void tl_push(token_list_t *tl, tok_type_t type, char *value,
                    char *pattern, int has_glob, size_t pos)
{
    if (tl->count == tl->cap) {
        tl->cap   = tl->cap ? tl->cap * 2 : 16;
        tl->items = xrealloc(tl->items, tl->cap * sizeof(token_t));
    }
    tl->items[tl->count].type     = type;
    tl->items[tl->count].value    = value;
    tl->items[tl->count].pattern  = pattern;
    tl->items[tl->count].has_glob = has_glob;
    tl->items[tl->count].pos      = pos;
    tl->count++;
}

/* A character that must never be treated as a glob metacharacter. */
static void add_literal(word_t *w, char c)
{
    w->in_word = 1;
    sb_putc(&w->val, c);
    if (strchr("*?[]\\", c))
        sb_putc(&w->pat, '\\');
    sb_putc(&w->pat, c);
}

static void add_literal_str(word_t *w, const char *s)
{
    w->in_word = 1;
    while (*s)
        add_literal(w, *s++);
}

/* An ordinary unquoted character. */
static void add_plain(word_t *w, char c)
{
    w->in_word = 1;
    sb_putc(&w->val, c);
    sb_putc(&w->pat, c);
    if (c == '*' || c == '?' || c == '[')
        w->has_glob = 1;
}

static void finish_word(token_list_t *tl, word_t *w)
{
    if (!w->in_word)
        return;
    if (w->val.len == 0 && !w->quoted) {
        /* e.g. $UNSET_VAR on its own: the word disappears, like in bash */
        w->val.len = w->pat.len = 0;
        w->val.buf[0] = w->pat.buf[0] = '\0';
    } else {
        tl_push(tl, TOK_WORD, sb_take(&w->val), sb_take(&w->pat),
                w->has_glob, 0);
    }
    w->in_word = w->has_glob = w->quoted = 0;
}

static int is_name_start(int c) { return isalpha(c) || c == '_'; }
static int is_name_char(int c)  { return isalnum(c) || c == '_'; }

/* line[*i] is '$'. Append its expansion to w and move *i past it. */
static void expand_dollar(const char *line, size_t *i, word_t *w)
{
    size_t j = *i + 1;
    char   num[32];

    w->in_word = 1;

    if (line[j] == '?') {
        snprintf(num, sizeof num, "%d", g_shell.last_status);
        add_literal_str(w, num);
        *i = j + 1;
        return;
    }
    if (line[j] == '$') {
        snprintf(num, sizeof num, "%ld", (long)getpid());
        add_literal_str(w, num);
        *i = j + 1;
        return;
    }
    if (line[j] == '{') {
        size_t k = j + 1;
        while (line[k] && line[k] != '}')
            k++;
        if (line[k] == '}' && k > j + 1) {
            char       *name = xstrndup(line + j + 1, k - j - 1);
            const char *v    = getenv(name);
            if (v)
                add_literal_str(w, v);
            free(name);
            *i = k + 1;
            return;
        }
        add_literal(w, '$');     /* malformed ${ : keep it literally */
        *i = j;
        return;
    }
    if (is_name_start((unsigned char)line[j])) {
        size_t k = j;
        while (is_name_char((unsigned char)line[k]))
            k++;
        char       *name = xstrndup(line + j, k - j);
        const char *v    = getenv(name);
        if (v)
            add_literal_str(w, v);
        free(name);
        *i = k;
        return;
    }
    add_literal(w, '$');         /* a lone $ */
    *i = j;
}

static int is_operator_char(char c)
{
    return c != '\0' && strchr("|&;<>", c) != NULL;
}

int lex_line(const char *line, token_list_t *out)
{
    word_t w;
    size_t i = 0;

    memset(out, 0, sizeof *out);
    word_init(&w);

    while (line[i]) {
        char c = line[i];

        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            finish_word(out, &w);
            i++;
            continue;
        }

        if (c == '#' && !w.in_word)
            break;                                  /* comment */

        /* 2> 2>> 2>&1 - only when the 2 starts a new word */
        if (c == '2' && !w.in_word && line[i + 1] == '>') {
            if (line[i + 2] == '>') {
                tl_push(out, TOK_ERR_DGT, NULL, NULL, 0, i);
                i += 3;
            } else if (line[i + 2] == '&' && line[i + 3] == '1') {
                tl_push(out, TOK_ERR_TO_OUT, NULL, NULL, 0, i);
                i += 4;
            } else {
                tl_push(out, TOK_ERR_GT, NULL, NULL, 0, i);
                i += 2;
            }
            continue;
        }

        if (is_operator_char(c)) {
            char n = line[i + 1];
            finish_word(out, &w);
            if (c == '|') {
                if (n == '|') { tl_push(out, TOK_OR, NULL, NULL, 0, i); i += 2; }
                else          { tl_push(out, TOK_PIPE, NULL, NULL, 0, i); i++; }
            } else if (c == '&') {
                if (n == '&') { tl_push(out, TOK_AND, NULL, NULL, 0, i); i += 2; }
                else          { tl_push(out, TOK_AMP, NULL, NULL, 0, i); i++; }
            } else if (c == ';') {
                tl_push(out, TOK_SEMI, NULL, NULL, 0, i);
                i++;
            } else if (c == '<') {
                if (n == '<') {
                    msh_error("here-documents (<<) are not supported");
                    goto fail;
                }
                tl_push(out, TOK_LT, NULL, NULL, 0, i);
                i++;
            } else { /* '>' */
                if (n == '>') { tl_push(out, TOK_DGT, NULL, NULL, 0, i); i += 2; }
                else          { tl_push(out, TOK_GT, NULL, NULL, 0, i); i++; }
            }
            continue;
        }

        if (c == '\'') {
            w.in_word = w.quoted = 1;
            i++;
            while (line[i] && line[i] != '\'')
                add_literal(&w, line[i++]);
            if (!line[i]) {
                msh_error("syntax error: unterminated single quote");
                goto fail;
            }
            i++;
            continue;
        }

        if (c == '"') {
            w.in_word = w.quoted = 1;
            i++;
            while (line[i] && line[i] != '"') {
                if (line[i] == '\\' && line[i + 1] &&
                    strchr("\"\\$`", line[i + 1])) {
                    add_literal(&w, line[i + 1]);
                    i += 2;
                } else if (line[i] == '$') {
                    expand_dollar(line, &i, &w);
                } else {
                    add_literal(&w, line[i++]);
                }
            }
            if (!line[i]) {
                msh_error("syntax error: unterminated double quote");
                goto fail;
            }
            i++;
            continue;
        }

        if (c == '\\') {
            if (line[i + 1]) {
                w.quoted = 1;
                add_literal(&w, line[i + 1]);
                i += 2;
            } else {
                i++;
            }
            continue;
        }

        if (c == '$') {
            expand_dollar(line, &i, &w);
            continue;
        }

        if (c == '~' && !w.in_word) {
            char n = line[i + 1];
            if (n == '\0' || n == '/' || n == ' ' || n == '\t' ||
                n == '\n' || is_operator_char(n)) {
                const char *home = getenv("HOME");
                add_literal_str(&w, home ? home : "");
                i++;
                continue;
            }
        }

        add_plain(&w, c);
        i++;
    }

    finish_word(out, &w);
    word_free(&w);
    return 0;

fail:
    word_free(&w);
    token_list_free(out);
    return -1;
}

void token_list_free(token_list_t *tl)
{
    for (size_t i = 0; i < tl->count; i++) {
        free(tl->items[i].value);
        free(tl->items[i].pattern);
    }
    free(tl->items);
    memset(tl, 0, sizeof *tl);
}

const char *token_type_str(tok_type_t t)
{
    switch (t) {
    case TOK_WORD:       return "word";
    case TOK_PIPE:       return "|";
    case TOK_AND:        return "&&";
    case TOK_OR:         return "||";
    case TOK_SEMI:       return ";";
    case TOK_AMP:        return "&";
    case TOK_LT:         return "<";
    case TOK_GT:         return ">";
    case TOK_DGT:        return ">>";
    case TOK_ERR_GT:     return "2>";
    case TOK_ERR_DGT:    return "2>>";
    case TOK_ERR_TO_OUT: return "2>&1";
    }
    return "?";
}
