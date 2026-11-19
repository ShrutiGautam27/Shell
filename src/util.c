/*
 * util.c - memory helpers, a growable string buffer and error printing.
 */
#include "minishell.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        perror(MSH_NAME ": malloc");
        exit(1);
    }
    return p;
}

void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        perror(MSH_NAME ": realloc");
        exit(1);
    }
    return q;
}

char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char  *d = xmalloc(n);
    memcpy(d, s, n);
    return d;
}

char *xstrndup(const char *s, size_t n)
{
    size_t len = strnlen(s, n);
    char  *d   = xmalloc(len + 1);
    memcpy(d, s, len);
    d[len] = '\0';
    return d;
}

void sb_init(sbuf_t *sb)
{
    sb->cap    = 32;
    sb->len    = 0;
    sb->buf    = xmalloc(sb->cap);
    sb->buf[0] = '\0';
}

void sb_putc(sbuf_t *sb, char c)
{
    if (sb->len + 2 > sb->cap) {
        sb->cap *= 2;
        sb->buf = xrealloc(sb->buf, sb->cap);
    }
    sb->buf[sb->len++] = c;
    sb->buf[sb->len]   = '\0';
}

void sb_puts(sbuf_t *sb, const char *s)
{
    while (*s)
        sb_putc(sb, *s++);
}

char *sb_take(sbuf_t *sb)
{
    char *out = sb->buf;
    sb_init(sb);
    return out;
}

void sb_free(sbuf_t *sb)
{
    free(sb->buf);
    sb->buf = NULL;
    sb->len = sb->cap = 0;
}

void msh_error(const char *fmt, ...)
{
    va_list ap;
    fflush(stdout);
    fputs(MSH_NAME ": ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

int is_blank(const char *s)
{
    for (; *s; s++)
        if (!isspace((unsigned char)*s))
            return 0;
    return 1;
}
