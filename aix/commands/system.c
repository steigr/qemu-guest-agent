/* system.c - host name, time, time zone, load, OS, processors, filesystems, interfaces, users and
 * shutdown, on AIX 7.3.
 *
 * libperfstat gives the load; mntctl() the mounted filesystems; SIOCGIFCONF the IPv4 and link-layer
 * addresses, as on the BSDs (AIX's sockaddrs carry sa_len); ifconfig -a the IPv6 ones; getutxent()
 * the logged-in users; oslevel -s the technology level and service pack. */
#include "../core/dispatch.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <sys/ioctl.h>
#include <sys/mntctl.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/vfs.h>
#include <sys/vmount.h>
#include <errno.h>
#include <fcntl.h>
#include <libperfstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

#define QGA_NS_PER_SEC 1000000000LL

static int cmd_host_name(const json *args, json **ret, char *err, size_t errlen)
{
    char name[256];
    json *o;

    (void)args;
    if (gethostname(name, sizeof name) < 0)
        return qga_seterr(err, errlen, "gethostname failed: %s", strerror(errno));
    name[sizeof name - 1] = '\0';
    o = json_obj();
    json_obj_set(o, "host-name", json_str(name));
    *ret = o;
    return 0;
}

static int cmd_get_time(const json *args, json **ret, char *err, size_t errlen)
{
    struct timeval tv;

    (void)args;
    if (gettimeofday(&tv, NULL) < 0)
        return qga_seterr(err, errlen, "gettimeofday failed: %s", strerror(errno));
    *ret = json_int((qga_i64)tv.tv_sec * QGA_NS_PER_SEC + (qga_i64)tv.tv_usec * 1000);
    return 0;
}

static int cmd_set_time(const json *args, json **ret, char *err, size_t errlen)
{
    qga_i64 ns;
    struct timeval tv;

    (void)ret;
    if (!args || !json_obj_get(args, "time"))
        return qga_seterr(err, errlen, "setting the time from the hardware clock is not supported");
    if (qga_need_int(args, "time", &ns, err, errlen))
        return 1;
    tv.tv_sec = (time_t)(ns / QGA_NS_PER_SEC);
    tv.tv_usec = (long)((ns % QGA_NS_PER_SEC) / 1000);
    if (settimeofday(&tv, NULL) < 0)
        return qga_seterr(err, errlen, "settimeofday failed: %s", strerror(errno));
    return 0;
}

/* AIX's struct tm has no tm_zone or tm_gmtoff: the zone's names are tzset()'s, and the offset is
 * local time less UTC, worked out from the two. */
static int cmd_get_timezone(const json *args, json **ret, char *err, size_t errlen)
{
    time_t now = time(NULL);
    struct tm lt, ut;
    struct tm *t;
    long offset;
    json *o;

    (void)args;
    tzset();
    t = localtime(&now);
    if (!t)
        return qga_seterr(err, errlen, "localtime failed");
    lt = *t;
    t = gmtime(&now);
    if (!t)
        return qga_seterr(err, errlen, "gmtime failed");
    ut = *t;
    offset = (long)(lt.tm_hour - ut.tm_hour) * 3600 + (long)(lt.tm_min - ut.tm_min) * 60 +
             (lt.tm_sec - ut.tm_sec);
    if (lt.tm_year != ut.tm_year)
        offset += lt.tm_year > ut.tm_year ? 86400 : -86400;
    else if (lt.tm_yday != ut.tm_yday)
        offset += lt.tm_yday > ut.tm_yday ? 86400 : -86400;
    o = json_obj();
    json_obj_set(o, "zone", json_str(tzname[lt.tm_isdst > 0 ? 1 : 0]));
    json_obj_set(o, "offset", json_int(offset));
    *ret = o;
    return 0;
}

static int cmd_get_load(const json *args, json **ret, char *err, size_t errlen)
{
    perfstat_cpu_total_t t;
    json *o;

    (void)args;
    if (perfstat_cpu_total(NULL, &t, sizeof t, 1) != 1)
        return qga_seterr(err, errlen, "perfstat_cpu_total failed: %s", strerror(errno));
    o = json_obj();
    json_obj_set(o, "load1m", json_real((double)t.loadavg[0] / (double)(1 << SBITS)));
    json_obj_set(o, "load5m", json_real((double)t.loadavg[1] / (double)(1 << SBITS)));
    json_obj_set(o, "load15m", json_real((double)t.loadavg[2] / (double)(1 << SBITS)));
    *ret = o;
    return 0;
}

/* `oslevel -s`, 7300-04-00-2546, read once: it takes a second or two. */
static const char *os_level(void)
{
    static char level[64];
    static int done = 0;
    FILE *fp;

    if (done)
        return level;
    done = 1;
    level[0] = '\0';
    fp = popen("/usr/bin/oslevel -s 2>/dev/null", "r");
    if (fp) {
        if (fgets(level, sizeof level, fp)) {
            size_t n = strlen(level);

            while (n > 0 && (level[n - 1] == '\n' || level[n - 1] == ' '))
                level[--n] = '\0';
        }
        pclose(fp);
    }
    return level;
}

static int cmd_get_osinfo(const json *args, json **ret, char *err, size_t errlen)
{
    struct utsname un;
    char version[32], pretty[128];
    const char *level = os_level();
    json *o = json_obj();

    (void)args; (void)err; (void)errlen;
    version[0] = '\0';
    if (uname(&un) == 0) {
        /* uname's version and release are AIX's: "7" and "3". */
        sprintf(version, "%.8s.%.8s", un.version, un.release);
        json_obj_set(o, "kernel-release", json_str(un.release));
        json_obj_set(o, "kernel-version", json_str(un.version));
    }
    json_obj_set(o, "machine", json_str("ppc64"));
    sprintf(pretty, "AIX %s", level[0] ? level : version);
    json_obj_set(o, "name", json_str("AIX"));
    json_obj_set(o, "id", json_str("aix"));
    json_obj_set(o, "pretty-name", json_str(pretty));
    json_obj_set(o, "version", json_str(level[0] ? level : version));
    json_obj_set(o, "version-id", json_str(version));
    *ret = o;
    return 0;
}

static int cmd_get_vcpus(const json *args, json **ret, char *err, size_t errlen)
{
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN), k;
    json *a = json_arr();

    (void)args; (void)err; (void)errlen;
    if (ncpu < 1)
        ncpu = 1;
    for (k = 0; k < ncpu; k++) {
        json *c = json_obj();

        json_obj_set(c, "logical-id", json_int((qga_i64)k));
        json_obj_set(c, "online", json_bool(1));
        json_obj_set(c, "can-offline", json_bool(0));
        json_arr_add(a, c);
    }
    *ret = a;
    return 0;
}

/* The mounted filesystems, as mntctl(MCTL_QUERY) lists them: a buffer of struct vmount, each with
 * its strings after it. Returns the buffer (malloc'd) and the count, or NULL. Shared with freeze.c. */
char *qga_mounts(int *count)
{
    int size = 4096, n;
    char *buf;

    for (;;) {
        buf = (char *)qga_xmalloc((size_t)size);
        n = mntctl(MCTL_QUERY, size, buf);
        if (n > 0) {
            *count = n;
            return buf;
        }
        if (n < 0) {
            free(buf);
            return NULL;
        }
        size = *(int *)buf;             /* 0: the buffer was too small, and its first word says how big */
        free(buf);
        if (size <= 0 || size > 16 * 1024 * 1024)
            return NULL;
    }
}

/* A string of a vmount entry: what it says after the entry's header. */
const char *qga_vmount_str(struct vmount *vm, int which)
{
    return (const char *)vm + vm->vmt_data[which].vmt_off;
}

static const char *fs_type_name(int gfstype)
{
    switch (gfstype) {
    case MNT_J2: return "jfs2";
    case MNT_JFS: return "jfs";
    case MNT_NFS: return "nfs";
    case MNT_NFS3: return "nfs3";
    case MNT_CDROM: return "cdrfs";
    case MNT_PROCFS: return "procfs";
    case MNT_SFS: return "sfs";
    case MNT_CACHEFS: return "cachefs";
    case MNT_NFS4: return "nfs4";
    case MNT_NAMEFS: return "namefs";
    case MNT_AHAFS: return "ahafs";
    default: return "unknown";
    }
}

static int cmd_get_fsinfo(const json *args, json **ret, char *err, size_t errlen)
{
    int n, k;
    char *buf = qga_mounts(&n), *p;
    json *a;

    (void)args;
    if (!buf)
        return qga_seterr(err, errlen, "mntctl failed: %s", strerror(errno));
    a = json_arr();
    for (k = 0, p = buf; k < n; k++, p += ((struct vmount *)p)->vmt_length) {
        struct vmount *vm = (struct vmount *)p;
        const char *dev = qga_vmount_str(vm, VMT_OBJECT);
        const char *mnt = qga_vmount_str(vm, VMT_STUB);
        const char *base = strrchr(dev, '/');
        struct statvfs sv;
        json *e;

        /* What has no blocks of its own carries nothing worth reporting. */
        if (vm->vmt_gfstype == MNT_PROCFS || vm->vmt_gfstype == MNT_NAMEFS || vm->vmt_gfstype == MNT_AHAFS)
            continue;
        e = json_obj();
        json_obj_set(e, "name", json_str(base ? base + 1 : dev));
        json_obj_set(e, "mountpoint", json_str(mnt));
        json_obj_set(e, "type", json_str(fs_type_name(vm->vmt_gfstype)));
        if (statvfs(mnt, &sv) == 0) {
            qga_i64 fr = (qga_i64)sv.f_frsize ? (qga_i64)sv.f_frsize : (qga_i64)sv.f_bsize;

            json_obj_set(e, "used-bytes", json_int(((qga_i64)sv.f_blocks - (qga_i64)sv.f_bfree) * fr));
            json_obj_set(e, "total-bytes", json_int((qga_i64)sv.f_blocks * fr));
        }
        json_obj_set(e, "disk", json_arr());
        json_arr_add(a, e);
    }
    free(buf);
    *ret = a;
    return 0;
}

static json *find_iface(json *list, const char *name)
{
    size_t k;

    for (k = 0; k < list->n; k++) {
        json *nm = json_obj_get(list->items[k], "name");

        if (nm && strcmp(nm->s, name) == 0)
            return list->items[k];
    }
    return NULL;
}

static json *iface(json *list, const char *name)
{
    json *ent = find_iface(list, name);

    if (!ent) {
        ent = json_obj();
        json_obj_set(ent, "name", json_str(name));
        json_arr_add(list, ent);
    }
    return ent;
}

static void add_address(json *ent, const char *type, const char *addr, int prefix)
{
    json *addrs = json_obj_get(ent, "ip-addresses");
    json *a = json_obj();

    if (!addrs) {
        addrs = json_arr();
        json_obj_set(ent, "ip-addresses", addrs);
    }
    json_obj_set(a, "ip-address-type", json_str(type));
    json_obj_set(a, "ip-address", json_str(addr));
    if (prefix >= 0)
        json_obj_set(a, "prefix", json_int(prefix));
    json_arr_add(addrs, a);
}

static int prefix_len(unsigned long mask_be)
{
    unsigned long m = ntohl((unsigned long)mask_be) & 0xFFFFFFFFUL;
    int n = 0;

    while (m & 0x80000000UL) {
        n++;
        m = (m << 1) & 0xFFFFFFFFUL;
    }
    return n;
}

/* IPv6 addresses, from `ifconfig -a`: "inet6 ADDR%SCOPE/PREFIX" under each "name: flags=" line. */
static void add_ipv6(json *list)
{
    FILE *fp = popen("/usr/sbin/ifconfig -a 2>/dev/null", "r");
    char line[512], name[IFNAMSIZ + 1];

    if (!fp)
        return;
    name[0] = '\0';
    while (fgets(line, sizeof line, fp)) {
        if (line[0] != ' ' && line[0] != '\t') {
            char *c = strchr(line, ':');

            name[0] = '\0';
            if (c && (size_t)(c - line) <= IFNAMSIZ) {
                memcpy(name, line, (size_t)(c - line));
                name[c - line] = '\0';
            }
        } else if (name[0]) {
            char *p = strstr(line, "inet6 ");
            char addr[96];
            int prefix = -1, n = 0;

            if (!p)
                continue;
            p += 6;
            while (*p && *p != ' ' && *p != '%' && *p != '/' && *p != '\n' && n < (int)sizeof addr - 1)
                addr[n++] = *p++;
            addr[n] = '\0';
            while (*p && *p != ' ' && *p != '/' && *p != '\n')
                p++;                    /* the scope */
            if (*p == '/')
                prefix = atoi(p + 1);
            else if ((p = strstr(line, "prefixlen ")) != NULL)
                prefix = atoi(p + 10);
            add_address(iface(list, name), "ipv6", addr, prefix);
        }
    }
    pclose(fp);
}

static int cmd_network_get_interfaces(const json *args, json **ret, char *err, size_t errlen)
{
    struct ifconf ifc;
    int size = 16384, s;
    char *buf, *p;
    json *list;

    (void)args;
    s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0)
        return qga_seterr(err, errlen, "socket failed: %s", strerror(errno));
#ifdef SIOCGSIZIFCONF
    /* SIOCGSIZIFCONF says how much SIOCGIFCONF needs. */
    if (ioctl(s, SIOCGSIZIFCONF, &size) < 0 || size <= 0)
        size = 16384;
#endif
    buf = (char *)qga_xmalloc((size_t)size);
    ifc.ifc_len = size;
    ifc.ifc_buf = buf;
    if (ioctl(s, SIOCGIFCONF, &ifc) < 0) {
        int e = errno;

        close(s);
        free(buf);
        return qga_seterr(err, errlen, "SIOCGIFCONF failed: %s", strerror(e));
    }
    list = json_arr();
    for (p = buf; p < buf + ifc.ifc_len; ) {
        struct ifreq *ifr = (struct ifreq *)p;
        size_t len = sizeof ifr->ifr_name + ifr->ifr_addr.sa_len;
        char name[IFNAMSIZ + 1];
        json *ent;

        if (len < sizeof *ifr)
            len = sizeof *ifr;
        p += len;
        memcpy(name, ifr->ifr_name, IFNAMSIZ);
        name[IFNAMSIZ] = '\0';
        ent = iface(list, name);
        if (ifr->ifr_addr.sa_family == AF_LINK) {
            struct sockaddr_dl *sdl = (struct sockaddr_dl *)&ifr->ifr_addr;

            if (sdl->sdl_alen == 6) {
                unsigned char *m = (unsigned char *)LLADDR(sdl);
                char mac[20];

                sprintf(mac, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
                json_obj_set(ent, "hardware-address", json_str(mac));
            }
        } else if (ifr->ifr_addr.sa_family == AF_INET) {
            struct sockaddr_in *sin = (struct sockaddr_in *)&ifr->ifr_addr;
            struct ifreq req;
            int prefix = -1;

            memset(&req, 0, sizeof req);
            memcpy(req.ifr_name, ifr->ifr_name, IFNAMSIZ);
            memcpy(&req.ifr_addr, &ifr->ifr_addr, sizeof(struct sockaddr_in));
            if (ioctl(s, SIOCGIFNETMASK, &req) == 0)
                prefix = prefix_len(((struct sockaddr_in *)&req.ifr_addr)->sin_addr.s_addr);
            add_address(ent, "ipv4", inet_ntoa(sin->sin_addr), prefix);
        }
    }
    close(s);
    free(buf);
    add_ipv6(list);
    *ret = list;
    return 0;
}

static int cmd_get_users(const json *args, json **ret, char *err, size_t errlen)
{
    struct utmpx *ut;
    json *a = json_arr();

    (void)args; (void)err; (void)errlen;
    setutxent();
    while ((ut = getutxent()) != NULL) {
        char user[sizeof ut->ut_user + 1];
        json *e;

        if (ut->ut_type != USER_PROCESS || ut->ut_user[0] == '\0')
            continue;
        memcpy(user, ut->ut_user, sizeof ut->ut_user);
        user[sizeof ut->ut_user] = '\0';
        e = json_obj();
        json_obj_set(e, "user", json_str(user));
        json_obj_set(e, "login-time", json_real((double)ut->ut_tv.tv_sec + ut->ut_tv.tv_usec / 1e6));
        json_arr_add(a, e);
    }
    endutxent();
    *ret = a;
    return 0;
}

/* AIX's own shutdown, at once: -F is fast and powers the machine off, -h halts it, -r restarts it.
 * It runs on after the agent has, or has not, answered, and the agent is one of what it ends. */
static int cmd_shutdown(const json *args, json **ret, char *err, size_t errlen)
{
    const char *mode = "powerdown";
    const char *flag;
    pid_t pid;

    (void)ret;
    if (qga_opt_str(args, "mode", &mode, err, errlen))
        return 1;
    if (strcmp(mode, "powerdown") == 0)
        flag = "-F";
    else if (strcmp(mode, "halt") == 0)
        flag = "-Fh";
    else if (strcmp(mode, "reboot") == 0)
        flag = "-Fr";
    else
        return qga_seterr(err, errlen, "mode is invalid (valid values are: halt|powerdown|reboot)");
    qga_log("shutting down: %s", mode);
    pid = fork();
    if (pid < 0)
        return qga_seterr(err, errlen, "fork failed: %s", strerror(errno));
    if (pid == 0) {
        setsid();
        chdir("/");
        execl("/usr/sbin/shutdown", "shutdown", flag, (char *)NULL);
        _exit(127);
    }
    return 0;           /* QGA_NOREPLY: the guest goes down without answering */
}

void qga_system_register(void)
{
    qga_register("guest-get-host-name", cmd_host_name);
    qga_register("guest-get-hostname", cmd_host_name);
    qga_register("guest-get-time", cmd_get_time);
    qga_register_ex("guest-set-time", cmd_set_time, QGA_BLOCK_FROZEN);
    qga_register("guest-get-timezone", cmd_get_timezone);
    qga_register("guest-get-load", cmd_get_load);
    qga_register("guest-get-osinfo", cmd_get_osinfo);
    qga_register("guest-get-vcpus", cmd_get_vcpus);
    qga_register("guest-get-fsinfo", cmd_get_fsinfo);
    qga_register("guest-network-get-interfaces", cmd_network_get_interfaces);
    qga_register("guest-get-users", cmd_get_users);
    qga_register_ex("guest-shutdown", cmd_shutdown, QGA_NOREPLY | QGA_BLOCK_FROZEN);
}
