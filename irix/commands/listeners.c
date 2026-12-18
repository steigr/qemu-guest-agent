/* listeners.c - guest-network-get-listeners: every socket that listens, its address and family,
 * beside the guest's interfaces, so that a host can tell a socket on one NIC from one on another.
 * The Mac OS X agent's command (0.3.1), answered the same way.
 *
 * IRIX keeps its socket tables in the kernel only. netstat reads them from /dev/kmem, after finding
 * them in /unix's symbols, and the layout of the structures differs between the 32- and 64-bit
 * kernels: not something to copy into an agent that is one n32 binary for every 6.5 machine. So the
 * agent runs `/usr/etc/netstat -an -f inet` and reads its table. That takes about a second of an
 * emulated IP28 (1.2 s, 0.5 s of it CPU, under IRIS), so it is not waited for in the loop: the
 * command answers later (QGA_LATER), from this file's poller, once netstat has exited. Requests that
 * come meanwhile wait for that answer (transport/serve.c).
 *
 * IPv4 only: IRIX 6.5 has no IPv6. */
#include "../core/dispatch.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NETSTAT_PATH "/usr/etc/netstat"
#define NETSTAT_MAX (1024 * 1024)   /* its table, at most */

const char *qga_listeners_netstat = NETSTAT_PATH;
int qga_listeners_timeout = 30;     /* seconds before netstat is killed, and the request fails */

static struct {
    int running;
    pid_t pid;
    int fd;                         /* its stdout, -1 once at its end */
    int reaped, status;
    time_t started;
    sbuf out;
} ns;

/* "*.23" or "192.168.0.2.23": the address and the port after its last dot. 0 if it is neither. */
static int split_endpoint(const char *s, char *host, size_t hostlen, long *port)
{
    const char *dot = strrchr(s, '.');
    char *end;

    if (!dot || dot == s || (size_t)(dot - s) >= hostlen || dot[1] == '\0')
        return 0;
    *port = strtol(dot + 1, &end, 10);
    if (*end != '\0' || *port < 0 || *port > 65535)
        return 0;
    memcpy(host, s, (size_t)(dot - s));
    host[dot - s] = '\0';
    return 1;
}

/* The listeners in netstat -an's table: TCP in LISTEN, and UDP with no peer, UDP having no
 * listening state. Whether its address makes a socket reachable is the host's to say. */
static json *parse_table(const char *text)
{
    json *list = json_arr();
    const char *line = text;

    while (*line) {
        const char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        char buf[512], proto[16], local[128], foreign[128], state[32], host[128];
        long rq, sq, port;
        int n;

        if (len < sizeof buf) {
            memcpy(buf, line, len);
            buf[len] = '\0';
            state[0] = '\0';
            n = sscanf(buf, "%15s %ld %ld %127s %127s %31s", proto, &rq, &sq, local, foreign, state);
            if (n >= 5 && split_endpoint(local, host, sizeof host, &port) &&
                ((strcmp(proto, "tcp") == 0 && n == 6 && strcmp(state, "LISTEN") == 0) ||
                 (strcmp(proto, "udp") == 0 && strcmp(foreign, "*.*") == 0))) {
                json *o = json_obj();

                json_obj_set(o, "protocol", json_str(proto));
                json_obj_set(o, "family", json_str("ipv4"));
                json_obj_set(o, "address", json_str(host));
                json_obj_set(o, "port", json_int(port));
                json_arr_add(list, o);
            }
        }
        line += len + (nl ? 1 : 0);
    }
    return list;
}

static void finish(const char *failure)
{
    char err[160];

    if (ns.fd >= 0) {
        close(ns.fd);
        ns.fd = -1;
    }
    ns.running = 0;
    if (failure) {
        sb_free(&ns.out);
        qga_answer(NULL, failure);
        return;
    }
    if (!(WIFEXITED(ns.status) && WEXITSTATUS(ns.status) == 0)) {
        sb_free(&ns.out);
        sprintf(err, "%.100s failed (status 0x%x)", qga_listeners_netstat, (unsigned)ns.status);
        qga_answer(NULL, err);
        return;
    }
    {
        json *o = json_obj(), *ifaces = NULL;

        json_obj_set(o, "listeners", parse_table(sb_cstr(&ns.out)));
        sb_free(&ns.out);
        err[0] = '\0';
        if (qga_network_interfaces(&ifaces, err, sizeof err) != 0) {
            json_free(o);
            qga_answer(NULL, err);
            return;
        }
        json_obj_set(o, "interfaces", ifaces);
        qga_answer(o, NULL);
    }
}

static void poll_fill(fd_set *r, fd_set *w, int *maxfd)
{
    (void)w;
    if (ns.running && ns.fd >= 0) {
        FD_SET(ns.fd, r);
        if (ns.fd > *maxfd)
            *maxfd = ns.fd;
    }
}

static void poll_service(void)
{
    char buf[4096];

    if (!ns.running)
        return;
    while (ns.fd >= 0) {
        ssize_t n = read(ns.fd, buf, sizeof buf);

        if (n > 0) {
            if (ns.out.len + (size_t)n <= NETSTAT_MAX)
                sb_append(&ns.out, buf, (size_t)n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno == EAGAIN)
            break;
        close(ns.fd);               /* its end */
        ns.fd = -1;
    }
    if (!ns.reaped) {
        pid_t r = waitpid(ns.pid, &ns.status, WNOHANG);

        if (r == ns.pid)
            ns.reaped = 1;
        else if (r < 0 && errno == ECHILD) {
            ns.reaped = 1;          /* reaped by the kernel: what it wrote is what there is */
            ns.status = 0;
        }
    }
    if (ns.reaped && ns.fd < 0) {
        finish(NULL);
        return;
    }
    if (time(NULL) - ns.started >= qga_listeners_timeout) {
        kill(ns.pid, SIGKILL);
        waitpid(ns.pid, &ns.status, 0);
        finish("netstat did not finish in time");
    }
}

static const qga_poller poller = { poll_fill, poll_service };

static int cmd_get_listeners(const json *args, json **ret, char *err, size_t errlen)
{
    int p[2], fl;
    pid_t pid;

    (void)args;
    (void)ret;
    if (ns.running)
        return qga_seterr(err, errlen, "netstat is still running for an earlier request");
    if (pipe(p) < 0)
        return qga_seterr(err, errlen, "pipe failed: %s", strerror(errno));
    pid = fork();
    if (pid < 0) {
        int e = errno;

        close(p[0]);
        close(p[1]);
        return qga_seterr(err, errlen, "fork failed: %s", strerror(e));
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR), k;

        qga_default_signals();
        dup2(devnull, 0);
        dup2(p[1], 1);
        dup2(devnull, 2);
        for (k = 3; k < 256; k++)
            close(k);
        execl(qga_listeners_netstat, "netstat", "-an", "-f", "inet", (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    fl = fcntl(p[0], F_GETFL, 0);
    if (fl >= 0)
        fcntl(p[0], F_SETFL, fl | O_NONBLOCK);
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    ns.running = 1;
    ns.pid = pid;
    ns.fd = p[0];
    ns.reaped = 0;
    ns.status = 0;
    ns.started = time(NULL);
    sb_init(&ns.out);
    return QGA_LATER;
}

void qga_listeners_register(void)
{
    ns.fd = -1;
    sb_init(&ns.out);
    qga_register("guest-network-get-listeners", cmd_get_listeners);
    qga_add_poller(&poller);
}
