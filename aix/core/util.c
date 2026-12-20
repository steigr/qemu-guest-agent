#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Out of memory is fatal: the service wrapper restarts the agent. */
static void oom(void)
{
    fputs("qemu-guest-agent: out of memory\n", stderr);
    exit(1);
}

void *qga_xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p)
        oom();
    return p;
}

void *qga_xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
        oom();
    return p;
}

char *qga_xstrndup(const char *s, size_t n)
{
    char *d = (char *)qga_xmalloc(n + 1);
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

char *qga_xstrdup(const char *s)
{
    return qga_xstrndup(s, strlen(s));
}

void sb_init(sbuf *b)
{
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void sb_free(sbuf *b)
{
    free(b->p);
    sb_init(b);
}

void sb_reset(sbuf *b)
{
    b->len = 0;
}

static void sb_reserve(sbuf *b, size_t extra)
{
    size_t need = b->len + extra + 1;   /* +1 keeps room for the NUL */
    if (need > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
        while (cap < need)
            cap *= 2;
        b->p = (char *)qga_xrealloc(b->p, cap);
        b->cap = cap;
    }
}

void sb_putc(sbuf *b, int c)
{
    sb_reserve(b, 1);
    b->p[b->len++] = (char)c;
}

void sb_append(sbuf *b, const char *s, size_t n)
{
    sb_reserve(b, n);
    memcpy(b->p + b->len, s, n);
    b->len += n;
}

void sb_puts(sbuf *b, const char *s)
{
    sb_append(b, s, strlen(s));
}

const char *sb_cstr(sbuf *b)
{
    sb_reserve(b, 0);
    b->p[b->len] = '\0';
    return b->p;
}

/* Up to two logs: --log may be given twice.
 *
 * Both are opened non-blocking and written with one write(2) a line: what a log does not take at
 * once is dropped and counted, and the count is said before the next line it takes. A console that
 * stops draining would otherwise hold the agent at its next line, and every request with it (the
 * macOS agent's lesson). O_NOCTTY, so that the console does not become the terminal of an agent
 * that has none. */
#define MAX_LOGS 2
static int log_fds[MAX_LOGS];
static unsigned long log_dropped[MAX_LOGS];
static int log_count = 0;
int qga_verbose = 0;
static int log_paused = 0;

void qga_log_pause(int paused)
{
    log_paused = paused;
}

void qga_log_open(const char *path)
{
    int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_NONBLOCK | O_NOCTTY, 0666);

    if (fd < 0) {
        fprintf(stderr, "qemu-guest-agent: cannot open log %s\n", path);
        return;
    }
    if (log_count >= MAX_LOGS) {
        close(fd);
        return;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    log_fds[log_count] = fd;
    log_dropped[log_count++] = 0;
}

/* Writes a line to log k without waiting; returns how many of its bytes the log did not take. */
static size_t log_write(int k, const char *line, size_t len)
{
    ssize_t n;

    do
        n = write(log_fds[k], line, len);
    while (n < 0 && errno == EINTR);
    return n < 0 ? len : len - (size_t)n;
}

void qga_log(const char *fmt, ...)
{
    char ts[32], msg[1024], line[1200];
    time_t now = time(NULL);
    va_list ap;
    size_t len;
    int k;

    if (log_paused)
        return;
    if (strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&now)) == 0)
        ts[0] = '\0';
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    sprintf(line, "%s qemu-guest-agent: %s\n", ts, msg);      /* 31 + 19 + 1023 + 1 at most */
    if (log_count == 0) {
        fputs(line, stderr);
        fflush(stderr);
    }
    len = strlen(line);
    for (k = 0; k < log_count; k++) {
        if (log_dropped[k] > 0) {
            char note[128];

            /* Begins a line of its own: the last one may have been cut short. */
            sprintf(note, "\n%s qemu-guest-agent: %lu bytes of log dropped: the log did not drain\n",
                    ts, log_dropped[k]);
            if (log_write(k, note, strlen(note)) != 0) {
                log_dropped[k] += (unsigned long)len;       /* still not draining */
                continue;
            }
            log_dropped[k] = 0;
        }
        log_dropped[k] += (unsigned long)log_write(k, line, len);
    }
}

int qga_seterr(char *err, size_t errlen, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
    return 1;
}

#ifndef NSIG
#define NSIG 32
#endif

/* Dispositions set to ignore and the blocked mask both survive exec, and the agent's own are not
 * the command's to keep: 10.0-10.3's SystemStarter starts the StartupItem with SIGINT ignored, as a
 * shell's `&` does, and bash keeps a signal ignored on entry for everything it runs -- so ^C in a
 * session on Jaguar and Panther echoed and stopped nothing, and guest-exec-signal 2 did not either
 * (live, 2026-12-08: Perl under the agent saw $SIG{INT} = IGNORE). zsh, /bin/sh on 10.0 and 10.1,
 * resets it. */
void qga_default_signals(void)
{
    sigset_t none;
    int s;

    for (s = 1; s < NSIG; s++)
        if (s != SIGKILL && s != SIGSTOP)
            signal(s, SIG_DFL);
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
}

/* CRC-32 of IEEE 802.3, as zlib and Go's crc32.ChecksumIEEE compute it: what a part of a request
 * carries in "crc32" (core/dispatch.c). The table is made on first use. */
unsigned long qga_crc32(const unsigned char *p, size_t n)
{
    static unsigned long table[256];
    static int ready = 0;
    unsigned long c;
    size_t i;
    int k;

    if (!ready) {
        for (i = 0; i < 256; i++) {
            c = (unsigned long)i;
            for (k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320UL ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = 1;
    }
    c = 0xFFFFFFFFUL;
    for (i = 0; i < n; i++)
        c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return (c ^ 0xFFFFFFFFUL) & 0xFFFFFFFFUL;
}
