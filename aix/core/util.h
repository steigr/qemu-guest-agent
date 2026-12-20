/* util.h - allocation, growable string buffer, logging. C89. */
#ifndef QGA_UTIL_H
#define QGA_UTIL_H

#include <stddef.h>

/* 64-bit integer: `long long` is a GNU extension that GCC 2.95 accepts. */
typedef long long qga_i64;

void *qga_xmalloc(size_t n);
void *qga_xrealloc(void *p, size_t n);
char *qga_xstrdup(const char *s);
char *qga_xstrndup(const char *s, size_t n);

typedef struct {
    char *p;
    size_t len;
    size_t cap;
} sbuf;

void sb_init(sbuf *b);
void sb_free(sbuf *b);
void sb_reset(sbuf *b);
void sb_putc(sbuf *b, int c);
void sb_append(sbuf *b, const char *s, size_t n);
void sb_puts(sbuf *b, const char *s);
const char *sb_cstr(sbuf *b);   /* NUL-terminated view, valid until next write */

/* snprintf into an error buffer; always returns 1 so handlers can `return qga_seterr(...)`. */
int qga_seterr(char *err, size_t errlen, const char *fmt, ...);

/* Logging goes to stderr until qga_log_open() succeeds. */
void qga_log_open(const char *path);
void qga_log(const char *fmt, ...);
extern int qga_verbose;     /* --verbose: log every request and response */
/* While a filesystem is frozen nothing may be written to it, the log included: a write to a frozen
 * JFS2 blocks, and a blocked agent cannot thaw (commands/freeze.c). */
void qga_log_pause(int paused);

/* CRC-32 (IEEE 802.3, zlib's and Go's crc32.ChecksumIEEE) of n bytes at p: from 0 to 0xFFFFFFFF. */
unsigned long qga_crc32(const unsigned char *p, size_t n);

/* Every signal to its default and none blocked: what a command starts with, in the child between
 * fork and exec (commands/exec.c). */
void qga_default_signals(void);

#endif
