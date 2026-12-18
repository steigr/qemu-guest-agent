/* netstat.c - guest-network-get-listeners: every socket that listens, its address and family, beside
 * the guest's interfaces, so that a host can tell a socket on one NIC from a socket on another.
 *
 * HP-UX has no sysctl for the socket tables, and its MIB interface (/dev/ip with T_OPTMGMT) is
 * not worth the code for a table that `netstat -an` prints in well under a second. So the table is
 * netstat's: `-f inet` and `-f inet6`, read from a pipe. That runs inside the serve loop, like any
 * command, and holds requests up for as long as netstat takes.
 *
 * The macOS agent's netstat stand-in (an applet that answers `netstat -an -f inet` from the
 * kernel's tables) is not here: HP-UX's netstat is cheap enough. The applet entry points stay, so
 * that commands/exec.c is the macOS one; they only run the real netstat. */
#include "../core/dispatch.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NETSTAT_PATH "/usr/bin/netstat"

/* "*.22" or "10.0.2.15.22" or "::1.22": the address is all before the last dot, the port after. */
static int split_endpoint(const char *ep, char *host, size_t hostlen, long *port)
{
    const char *dot = strrchr(ep, '.');
    size_t n;
    char *end;

    if (!dot || dot == ep)
        return -1;
    *port = strtol(dot + 1, &end, 10);
    if (*end != '\0' || *port <= 0 || *port > 65535)
        return -1;
    n = (size_t)(dot - ep);
    if (n >= hostlen)
        return -1;
    memcpy(host, ep, n);
    host[n] = '\0';
    return 0;
}

/* Rows of `netstat -an -f FAMILY`: "tcp 0 0 *.22 *.* LISTEN", "udp 0 0 *.123 *.*". On -f inet6 the
 * protocol reads tcp6 or udp6 (and on some releases tcp and udp: the family is the one asked for). */
static int read_table(const char *family, json *list)
{
    char cmd[128], line[512];
    FILE *fp;
    int inet6 = strcmp(family, "inet6") == 0;

    sprintf(cmd, NETSTAT_PATH " -an -f %s 2>/dev/null", family);
    fp = popen(cmd, "r");
    if (!fp)
        return -1;
    while (fgets(line, sizeof line, fp)) {
        char proto[16], local[128], foreign[128], state[32], host[128];
        long rq, sq, port;
        int n, tcp;
        json *o;

        state[0] = '\0';
        n = sscanf(line, "%15s %ld %ld %127s %127s %31s", proto, &rq, &sq, local, foreign, state);
        if (n < 5)
            continue;
        if (strncmp(proto, "tcp", 3) == 0)
            tcp = 1;
        else if (strncmp(proto, "udp", 3) == 0)
            tcp = 0;
        else
            continue;
        /* TCP in LISTEN; UDP with no peer, UDP having no listening state. */
        if (tcp ? (n < 6 || strcmp(state, "LISTEN") != 0) : strcmp(foreign, "*.*") != 0)
            continue;
        if (split_endpoint(local, host, sizeof host, &port) != 0)
            continue;
        o = json_obj();
        json_obj_set(o, "protocol", json_str(tcp ? "tcp" : "udp"));
        json_obj_set(o, "family", json_str(inet6 ? "ipv6" : "ipv4"));
        json_obj_set(o, "address", json_str(host));
        json_obj_set(o, "port", json_int(port));
        json_arr_add(list, o);
    }
    return pclose(fp) == -1 ? -1 : 0;
}

static int cmd_get_listeners(const json *args, json **ret, char *err, size_t errlen)
{
    json *list = json_arr(), *ifaces = NULL, *o;

    (void)args;
    if (access(NETSTAT_PATH, X_OK) != 0) {
        json_free(list);
        return qga_seterr(err, errlen, "%s: %s", NETSTAT_PATH, strerror(errno));
    }
    if (read_table("inet", list) != 0) {
        json_free(list);
        return qga_seterr(err, errlen, "netstat -an -f inet failed: %s", strerror(errno));
    }
    read_table("inet6", list);  /* a system without IPv6 has no such table: that is no error */
    if (qga_network_interfaces(&ifaces, err, errlen) != 0) {
        json_free(list);
        return 1;
    }
    o = json_obj();
    json_obj_set(o, "listeners", list);
    json_obj_set(o, "interfaces", ifaces);
    *ret = o;
    return 0;
}

void qga_netstat_register(void)
{
    qga_register("guest-network-get-listeners", cmd_get_listeners);
}

int qga_netstat_native(void)
{
    return 0;
}

int qga_netstat_args_match(int argc, char **argv)
{
    (void)argc; (void)argv;
    return 0;
}

int qga_applet_netstat(int argc, char **argv)
{
    char **real = (char **)qga_xmalloc((argc + 2) * sizeof *real);
    int k;

    real[0] = NETSTAT_PATH;
    for (k = 0; k < argc; k++)
        real[k + 1] = argv[k];
    real[argc + 1] = NULL;
    execv(NETSTAT_PATH, real);
    fprintf(stderr, "netstat: %s: %s\n", NETSTAT_PATH, strerror(errno));
    return 1;
}

char *qga_netstat_rewrite(const char *script, const char *self)
{
    (void)script; (void)self;
    return NULL;
}
