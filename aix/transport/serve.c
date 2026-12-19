/* serve.c - the agent's one channel, AIX's /dev/vty1 (or stdin/stdout for the tests), served from
 * one loop that also waits on the children of guest-exec (qga_poller). A request is a line; 0xFF
 * drops what came before it.
 *
 * AIX's console driver has a fault this loop is shaped around: once some 4 KB have come to the port
 * and not been read, a write(2) to the port goes round in the kernel for ever, and the port is dead
 * until the guest restarts (dompteur's Go agent, 7300-04-00, 2026-12-17: a request of 4070 bytes
 * went through 300 times, one of 4600 never). Two things keep the unread input short:
 *
 *   - the host sends no line longer than 4 KB, and a longer request in parts (guest-request-part,
 *     core/dispatch.c);
 *   - this loop never sits in a write while input waits: the port is non-blocking, and while a
 *     reply is going out, what arrives is read into the line buffer before the next write. Lines
 *     read so are answered once the reply has gone, in order. */
#include "serve.h"
#include "tty.h"

#include "../core/dispatch.h"
#include "../core/util.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define MAX_LINE       (256 * 1024)
#define DELIM          0xFF
#define RETRY_SECONDS  2                /* port lost or not there yet */
#define WRITE_STALL_MS 3000             /* a peer that drains nothing for this long loses data */
#define STATS_SECONDS  60

typedef struct {
    int    open;
    int    rfd, wfd;
    int    discarding;
    int    eof;                         /* read_early saw the end of the input */
    sbuf   line;                        /* the request being read */
    sbuf   pending;                     /* bytes read while a reply was going out, not yet framed */
    char   name[64];
} conn;

/* The channel's traffic, logged once a minute while there is any: a port that has gone quiet on
 * the host's side has to be told apart from one that is talking and not being understood. */
static struct {
    unsigned long in, requests, out, stalled, resyncs, discarded, opens, early;
} st, st_logged;

static void msleep(int ms)
{
    struct timeval tv;

    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    select(0, NULL, NULL, NULL, &tv);
}

/* Reads what the port has into c->pending, without waiting: select() first, so that stdin, which
 * the tests serve and which may block, is read only when it has something. */
static void read_early(conn *c)
{
    unsigned char buf[4096];

    while (!c->eof) {
        fd_set r;
        struct timeval tv;
        ssize_t n;

        FD_ZERO(&r);
        FD_SET(c->rfd, &r);
        tv.tv_sec = 0;
        tv.tv_usec = 0;
        if (select(c->rfd + 1, &r, NULL, NULL, &tv) <= 0)
            return;
        n = read(c->rfd, buf, sizeof buf);
        if (n > 0) {
            st.in += (unsigned long)n;
            st.early += (unsigned long)n;
            sb_append(&c->pending, (const char *)buf, (size_t)n);
        } else if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
            c->eof = 1;                 /* the main loop ends the channel, after what was read */
        } else if (errno != EINTR) {
            return;
        }
    }
}

/* Never blocks for long: data the peer does not drain is dropped (a host that does not listen
 * looks like a slow one). While it waits for room, it reads. */
static void conn_write(conn *c, const char *buf, size_t len)
{
    int waited = 0;

    while (len > 0) {
        ssize_t n;
        fd_set r, w;
        struct timeval tv;
        int maxfd;

        read_early(c);
        n = write(c->wfd, buf, len);
        if (n > 0) {
            st.out += (unsigned long)n;
            buf += n;
            len -= (size_t)n;
            waited = 0;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n == 0 || errno == EAGAIN || errno == EWOULDBLOCK) {
            if (waited >= WRITE_STALL_MS) {
                st.stalled += (unsigned long)len;
                qga_log("%s: write stalled, dropping %lu bytes", c->name, (unsigned long)len);
                return;
            }
            FD_ZERO(&r);
            FD_ZERO(&w);
            FD_SET(c->wfd, &w);
            maxfd = c->wfd;
            if (!c->eof) {
                FD_SET(c->rfd, &r);
                if (c->rfd > maxfd)
                    maxfd = c->rfd;
            }
            tv.tv_sec = 0;
            tv.tv_usec = 100 * 1000;
            select(maxfd + 1, &r, &w, NULL, &tv);
            waited += 100;
            continue;
        }
        qga_log("%s: write failed: %s", c->name, strerror(errno));
        return;
    }
}

static void process_line(conn *c, const char *line, size_t len, sbuf *out)
{
    size_t s = 0;

    while (s < len && (line[s] == ' ' || line[s] == '\t' || line[s] == '\r'))
        s++;
    if (s == len)
        return;                         /* blank line */
    st.requests++;
    if (qga_verbose)
        qga_log("%s <- %.*s", c->name, (int)(len - s > 300 ? 300 : len - s), line + s);
    sb_reset(out);
    qga_handle(line + s, len - s, out);
    if (qga_verbose)
        qga_log("%s -> %.*s", c->name, (int)(out->len > 300 ? 300 : out->len), out->p);
    if (out->len > 0)
        conn_write(c, out->p, out->len);
}

static void feed(conn *c, const unsigned char *buf, size_t n, sbuf *out)
{
    size_t k;

    for (k = 0; k < n; k++) {
        unsigned char ch = buf[k];

        if (ch == DELIM) {              /* peer resync: drop partial input */
            st.resyncs++;
            if (c->line.len > 0)
                st.discarded++;
            sb_reset(&c->line);
            c->discarding = 0;
        } else if (ch == '\n') {
            if (c->discarding)
                st.discarded++;
            else
                process_line(c, c->line.p ? c->line.p : "", c->line.len, out);
            sb_reset(&c->line);
            c->discarding = 0;
        } else if (!c->discarding) {
            if (c->line.len >= MAX_LINE) {
                qga_log("%s: request line too long, discarding", c->name);
                sb_reset(&c->line);
                c->discarding = 1;
            } else {
                sb_putc(&c->line, ch);
            }
        }
    }
}

/* Frames what was read early, including what arrives while those requests are answered. */
static void feed_pending(conn *c, sbuf *out)
{
    while (c->pending.len > 0) {
        sbuf take = c->pending;

        sb_init(&c->pending);
        feed(c, (const unsigned char *)take.p, take.len, out);
        sb_free(&take);
    }
}

static void conn_close(conn *c)
{
    channel ch;

    if (!c->open)
        return;
    ch.rfd = c->rfd;
    ch.wfd = c->wfd;
    tty_close(&ch);
    sb_reset(&c->line);
    sb_reset(&c->pending);
    c->eof = 0;
    c->open = 0;
}

/* (Re)opens the port, quietly while nothing changes. */
static void tty_try(conn *c, const char *path, int *last_state)
{
    channel ch;

    if (tty_open(path, &ch) != 0) {
        if (*last_state != 1)
            qga_log("cannot open %s: %s", path, strerror(errno));
        *last_state = 1;
        return;
    }
    *last_state = 0;
    c->open = 1;
    c->rfd = ch.rfd;
    c->wfd = ch.wfd;
    /* After (re)open, input up to the first newline or 0xFF may be a stale tail. */
    c->discarding = strcmp(path, "-") != 0;
    strncpy(c->name, path, sizeof c->name - 1);
    c->name[sizeof c->name - 1] = '\0';
    st.opens++;
    qga_log("serving %s", path);
}

int qga_serve(const qga_serve_cfg *cfg)
{
    conn t;
    sbuf out;
    int stdio = strcmp(cfg->tty, "-") == 0;
    int tty_state = 99;
    time_t tty_next = 0;
    time_t stats_next = time(NULL) + STATS_SECONDS;
    unsigned char buf[4096];

    memset(&t, 0, sizeof t);
    sb_init(&t.line);
    sb_init(&t.pending);
    sb_init(&out);

    for (;;) {
        fd_set r, w;
        struct timeval tv;
        int maxfd = -1, rc;
        time_t now = time(NULL);

        if (now >= stats_next) {
            stats_next = now + STATS_SECONDS;
            if (memcmp(&st, &st_logged, sizeof st) != 0) {
                qga_log("channel: %lu bytes in (%lu while replying), %lu requests, %lu bytes out, "
                        "%lu dropped unsent, %lu resyncs, %lu partial lines discarded, %lu opens (totals)",
                        st.in, st.early, st.requests, st.out, st.stalled, st.resyncs, st.discarded,
                        st.opens);
                st_logged = st;
            }
        }
        if (!t.open && now >= tty_next) {
            tty_try(&t, cfg->tty, &tty_state);
            if (!t.open)
                tty_next = now + RETRY_SECONDS;
        }

        FD_ZERO(&r);
        FD_ZERO(&w);
        if (t.open) {
            FD_SET(t.rfd, &r);
            maxfd = t.rfd;
        }
        qga_poll_fill(&r, &w, &maxfd);
        tv.tv_sec = 1;
        tv.tv_usec = 0;
        rc = select(maxfd + 1, &r, &w, NULL, &tv);
        if (rc < 0 && errno != EINTR) {
            qga_log("select failed: %s", strerror(errno));
            msleep(100);
            continue;
        }
        qga_poll_service();             /* child I/O and reaping, also on timeout */

        if (t.open && ((rc > 0 && FD_ISSET(t.rfd, &r)) || t.eof)) {
            ssize_t n = t.eof ? 0 : read(t.rfd, buf, sizeof buf);

            if (n > 0) {
                st.in += (unsigned long)n;
                feed(&t, buf, (size_t)n, &out);
                feed_pending(&t, &out);
            }
            if (t.eof || n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR && errno != EWOULDBLOCK)) {
                if (stdio) {
                    feed_pending(&t, &out);
                    conn_close(&t);
                    break;              /* stdin's end is the end of a test */
                }
                qga_log(n == 0 ? "%s: end of file" : "%s: read failed", t.name);
                conn_close(&t);
                qga_log("channel lost, reopening");
                tty_next = time(NULL) + RETRY_SECONDS;
            }
        }
    }

    sb_free(&t.line);
    sb_free(&t.pending);
    sb_free(&out);
    return 0;
}
