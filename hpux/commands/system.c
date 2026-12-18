/* system.c - read-only system information plus time and shutdown, on HP-UX 11i v3.
 *
 * Load and processors come from pstat(2), filesystems from /etc/mnttab, IPv4 addresses from
 * SIOCGIFCONF. HP-UX lists no IPv6 address and no link-layer address through a socket ioctl, so those
 * come from `netstat -in -f inet6` and `lanscan`; lanscan's answer is kept, since a card's station
 * address does not change while the agent runs. */
#include "../core/dispatch.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/pstat.h>
#include <sys/socket.h>
#include <sys/time.h>
/* net/if.h pulls in machine/sys/getppdp.h, whose `extern union mpinfou spu_info[]` names a union
 * that only the kernel defines. HP C lets that pass; gcc does not. A union of that name for gcc
 * alone, as Python's and OpenSSH's builds do: nothing here uses it. */
#if defined(__GNUC__) && defined(__hpux)
union mpinfou { int dummy; };
#endif
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <errno.h>
#include <fcntl.h>
#include <mntent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

#define NS_PER_SEC 1000000000LL
#define NETSTAT "/usr/bin/netstat"
#define LANSCAN "/usr/sbin/lanscan"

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
    *ret = json_int((qga_i64)tv.tv_sec * NS_PER_SEC + (qga_i64)tv.tv_usec * 1000);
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
    tv.tv_sec = (time_t)(ns / NS_PER_SEC);
    tv.tv_usec = (long)((ns % NS_PER_SEC) / 1000);
    if (settimeofday(&tv, NULL) < 0)
        return qga_seterr(err, errlen, "settimeofday failed: %s", strerror(errno));
    return 0;
}

/* Seconds east of UTC now: the difference of local and universal time, as struct tm has no
 * tm_gmtoff on HP-UX. */
static long utc_offset(time_t now)
{
    struct tm l = *localtime(&now), g = *gmtime(&now);
    long d = (long)(l.tm_hour - g.tm_hour) * 3600 + (long)(l.tm_min - g.tm_min) * 60 +
             (long)(l.tm_sec - g.tm_sec);

    if (l.tm_year != g.tm_year)
        d += l.tm_year > g.tm_year ? 86400L : -86400L;
    else if (l.tm_yday != g.tm_yday)
        d += l.tm_yday > g.tm_yday ? 86400L : -86400L;
    return d;
}

static int cmd_get_timezone(const json *args, json **ret, char *err, size_t errlen)
{
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    json *o;

    (void)args;
    if (!tm)
        return qga_seterr(err, errlen, "localtime failed");
    o = json_obj();
    json_obj_set(o, "zone", json_str(tzname[tm->tm_isdst > 0]));
    json_obj_set(o, "offset", json_int((qga_i64)utc_offset(now)));
    *ret = o;
    return 0;
}

static int cmd_get_load(const json *args, json **ret, char *err, size_t errlen)
{
    struct pst_dynamic psd;
    json *o;

    (void)args;
    if (pstat_getdynamic(&psd, sizeof psd, 1, 0) < 0)
        return qga_seterr(err, errlen, "pstat_getdynamic failed: %s", strerror(errno));
    o = json_obj();
    json_obj_set(o, "load1m", json_real(psd.psd_avg_1_min));
    json_obj_set(o, "load5m", json_real(psd.psd_avg_5_min));
    json_obj_set(o, "load15m", json_real(psd.psd_avg_15_min));
    *ret = o;
    return 0;
}

static int cmd_get_osinfo(const json *args, json **ret, char *err, size_t errlen)
{
    struct utsname un;
    char version[64], pretty[128];
    json *o = json_obj();

    (void)args; (void)err; (void)errlen;
    if (uname(&un) < 0)
        memset(&un, 0, sizeof un);
    /* release is "B.11.31": the version is what follows the letter. */
    strncpy(version, un.release[0] && un.release[1] == '.' ? un.release + 2 : un.release,
            sizeof version - 1);
    version[sizeof version - 1] = '\0';
    sprintf(pretty, "HP-UX %.60s", un.release);
    json_obj_set(o, "name", json_str("HP-UX"));
    json_obj_set(o, "id", json_str("hpux"));
    json_obj_set(o, "pretty-name", json_str(pretty));
    json_obj_set(o, "version", json_str(un.release));
    json_obj_set(o, "version-id", json_str(version));
    json_obj_set(o, "kernel-release", json_str(un.release));
    json_obj_set(o, "kernel-version", json_str(un.version));
    json_obj_set(o, "machine", json_str(un.machine));
    *ret = o;
    return 0;
}

static int cmd_get_vcpus(const json *args, json **ret, char *err, size_t errlen)
{
    struct pst_dynamic psd;
    int ncpu = 1, online = 1, k;
    json *a = json_arr();

    (void)args; (void)err; (void)errlen;
    if (pstat_getdynamic(&psd, sizeof psd, 1, 0) >= 0) {
        ncpu = (int)psd.psd_max_proc_cnt;
        online = (int)psd.psd_proc_cnt;
    }
    if (ncpu < online)
        ncpu = online;
    if (ncpu < 1)
        ncpu = 1;
    for (k = 0; k < ncpu; k++) {
        json *c = json_obj();

        json_obj_set(c, "logical-id", json_int(k));
        json_obj_set(c, "online", json_bool(k < online));
        json_obj_set(c, "can-offline", json_bool(0));
        json_arr_add(a, c);
    }
    *ret = a;
    return 0;
}

static int cmd_get_fsinfo(const json *args, json **ret, char *err, size_t errlen)
{
    FILE *fp = setmntent(MNT_MNTTAB, "r");
    struct mntent *m;
    json *a;

    (void)args;
    if (!fp)
        return qga_seterr(err, errlen, "cannot read %s: %s", MNT_MNTTAB, strerror(errno));
    a = json_arr();
    while ((m = getmntent(fp)) != NULL) {
        const char *dev = strrchr(m->mnt_fsname, '/');
        struct statvfs vfs;
        json *e;

        if (strcmp(m->mnt_type, "autofs") == 0 || strcmp(m->mnt_type, "ignore") == 0)
            continue;
        e = json_obj();
        json_obj_set(e, "name", json_str(dev && dev[1] ? dev + 1 : m->mnt_fsname));
        json_obj_set(e, "mountpoint", json_str(m->mnt_dir));
        json_obj_set(e, "type", json_str(m->mnt_type));
        /* An NFS server that has gone would hang here, but so would everything else on it. */
        if (statvfs(m->mnt_dir, &vfs) == 0) {
            qga_i64 bs = (qga_i64)(vfs.f_frsize ? vfs.f_frsize : vfs.f_bsize);

            json_obj_set(e, "used-bytes", json_int(((qga_i64)vfs.f_blocks - (qga_i64)vfs.f_bfree) * bs));
            json_obj_set(e, "total-bytes", json_int((qga_i64)vfs.f_blocks * bs));
        }
        json_obj_set(e, "disk", json_arr());
        json_arr_add(a, e);
    }
    endmntent(fp);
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

/* The entry of an interface, made if there is none. A logical interface, lan0:1, is lan0's. */
static json *iface(json *list, const char *name)
{
    char base[IFNAMSIZ + 1];
    const char *colon = strchr(name, ':');
    size_t n = colon ? (size_t)(colon - name) : strlen(name);
    json *ent;

    if (n > IFNAMSIZ)
        n = IFNAMSIZ;
    memcpy(base, name, n);
    base[n] = '\0';
    ent = find_iface(list, base);
    if (!ent) {
        ent = json_obj();
        json_obj_set(ent, "name", json_str(base));
        json_arr_add(list, ent);
    }
    return ent;
}

static json *iface_addrs(json *ent)
{
    json *addrs = json_obj_get(ent, "ip-addresses");

    if (!addrs) {
        addrs = json_arr();
        json_obj_set(ent, "ip-addresses", addrs);
    }
    return addrs;
}

static int prefix_len(unsigned long mask)
{
    int n = 0;

    mask &= 0xFFFFFFFFUL;
    while (mask & 0x80000000UL) {
        n++;
        mask = (mask << 1) & 0xFFFFFFFFUL;
    }
    return n;
}

/* `netstat -in -f inet6`: "lan0  1500  fe80::a00:27ff:fe00:1/64  12  34" under a header. */
static void add_ipv6(json *list)
{
    FILE *fp = popen(NETSTAT " -in -f inet6 2>/dev/null", "r");
    char line[512];

    if (!fp)
        return;
    while (fgets(line, sizeof line, fp)) {
        char name[64], mtu[32], addr[128], *slash;
        json *a;

        if (sscanf(line, "%63s %31s %127s", name, mtu, addr) != 3 || strchr(addr, ':') == NULL ||
            strcmp(name, "Name") == 0)
            continue;
        a = json_obj();
        slash = strchr(addr, '/');
        if (slash)
            *slash = '\0';
        if (strchr(addr, '%'))
            *strchr(addr, '%') = '\0';
        json_obj_set(a, "ip-address-type", json_str("ipv6"));
        json_obj_set(a, "ip-address", json_str(addr));
        json_obj_set(a, "prefix", json_int(slash ? atoi(slash + 1) : 128));
        json_arr_add(iface_addrs(iface(list, name)), a);
    }
    pclose(fp);
}

/* lanscan's station addresses, by interface: "0/0/1/0 0x525400123456 0 UP lan0 snap0 1 ETHER Yes 119".
 * Read once: lanscan takes a while under emulation, and a card's address stays. */
#define MAX_MACS 16
static struct { char name[IFNAMSIZ + 1]; char mac[20]; } macs[MAX_MACS];
static int nmacs = -1;

static void read_macs(void)
{
    FILE *fp;
    char line[512];

    nmacs = 0;
    if (access(LANSCAN, X_OK) != 0 || (fp = popen(LANSCAN " 2>/dev/null", "r")) == NULL)
        return;
    while (fgets(line, sizeof line, fp) && nmacs < MAX_MACS) {
        char hw[64], station[64], crd[16], state[16], name[64];
        const char *h;
        int k;

        if (sscanf(line, "%63s %63s %15s %15s %63s", hw, station, crd, state, name) != 5 ||
            strncmp(station, "0x", 2) != 0 || strlen(station) != 14 || strlen(name) > IFNAMSIZ)
            continue;
        h = station + 2;
        for (k = 0; k < 6; k++)
            sprintf(macs[nmacs].mac + 3 * k, k < 5 ? "%c%c:" : "%c%c",
                    h[2 * k] | 0x20, h[2 * k + 1] | 0x20);   /* lower case: digits keep */
        strcpy(macs[nmacs].name, name);
        nmacs++;
    }
    pclose(fp);
}

static void add_mac(json *ent, const char *name)
{
    int k;

    if (nmacs < 0)
        read_macs();
    for (k = 0; k < nmacs; k++)
        if (strcmp(macs[k].name, name) == 0) {
            json_obj_set(ent, "hardware-address", json_str(macs[k].mac));
            return;
        }
}

static int cmd_network_get_interfaces(const json *args, json **ret, char *err, size_t errlen)
{
    enum { BUFSZ = 16384 };
    struct ifconf ifc;
    char *buf = (char *)qga_xmalloc(BUFSZ);
    char *p;
    int s;
    size_t k;
    json *list = json_arr();

    (void)args;
    s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) {
        free(buf);
        json_free(list);
        return qga_seterr(err, errlen, "socket failed: %s", strerror(errno));
    }
    ifc.ifc_len = BUFSZ;
    ifc.ifc_buf = buf;
    if (ioctl(s, SIOCGIFCONF, &ifc) < 0) {
        int e = errno;

        close(s);
        free(buf);
        json_free(list);
        return qga_seterr(err, errlen, "SIOCGIFCONF failed: %s", strerror(e));
    }
    for (p = buf; p + sizeof(struct ifreq) <= buf + ifc.ifc_len; p += sizeof(struct ifreq)) {
        struct ifreq *ifr = (struct ifreq *)p;
        char name[IFNAMSIZ + 1];
        json *ent;

        memcpy(name, ifr->ifr_name, IFNAMSIZ);
        name[IFNAMSIZ] = '\0';
        ent = iface(list, name);
        if (ifr->ifr_addr.sa_family == AF_INET) {
            struct sockaddr_in *sin = (struct sockaddr_in *)&ifr->ifr_addr;
            struct ifreq req;
            json *a = json_obj();

            json_obj_set(a, "ip-address-type", json_str("ipv4"));
            json_obj_set(a, "ip-address", json_str(inet_ntoa(sin->sin_addr)));
            memset(&req, 0, sizeof req);
            memcpy(req.ifr_name, ifr->ifr_name, IFNAMSIZ);
            if (ioctl(s, SIOCGIFNETMASK, &req) == 0)
                json_obj_set(a, "prefix", json_int(prefix_len(
                    (unsigned long)ntohl(((struct sockaddr_in *)&req.ifr_addr)->sin_addr.s_addr))));
            json_arr_add(iface_addrs(ent), a);
        }
    }
    close(s);
    free(buf);
    add_ipv6(list);
    for (k = 0; k < list->n; k++)
        add_mac(list->items[k], json_obj_get(list->items[k], "name")->s);
    *ret = list;
    return 0;
}

int qga_network_interfaces(json **ret, char *err, size_t errlen)
{
    return cmd_network_get_interfaces(NULL, ret, err, errlen);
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
        json_obj_set(e, "login-time", json_real((double)ut->ut_tv.tv_sec));
        json_arr_add(a, e);
    }
    endutxent();
    *ret = a;
    return 0;
}

/* shutdown(1M) must run from /, and asks nothing with -y. The A400 does not power off: halt and
 * powerdown both end at "OK to turn off power", where the host ends the machine. */
static int cmd_shutdown(const json *args, json **ret, char *err, size_t errlen)
{
    const char *mode = "powerdown", *how, *tool;
    pid_t pid;

    (void)ret;
    if (qga_opt_str(args, "mode", &mode, err, errlen))
        return 1;
    if (strcmp(mode, "powerdown") == 0 || strcmp(mode, "halt") == 0)
        how = "-h";
    else if (strcmp(mode, "reboot") == 0)
        how = "-r";
    else
        return qga_seterr(err, errlen, "mode is invalid (valid values are: halt|powerdown|reboot)");
    tool = access("/sbin/shutdown", X_OK) == 0 ? "/sbin/shutdown" : "/usr/sbin/shutdown";
    pid = fork();
    if (pid < 0)
        return qga_seterr(err, errlen, "fork failed: %s", strerror(errno));
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);

        setsid();
        chdir("/");
        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            dup2(dn, 2);
        }
        qga_default_signals();
        execl(tool, "shutdown", how, "-y", "0", (char *)NULL);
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
