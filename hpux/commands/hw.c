/* hw.c - memory blocks, CPU statistics, disks and disk statistics, from pstat(2).
 *
 * The Linux-shaped replies are filled with what HP-UX can provide; fields it cannot provide are
 * omitted (the schema marks them optional) rather than invented. Disks are 11i v3's agile names,
 * /dev/rdisk/diskN and its partitions diskN_pM; pstat names a disk by the device number of its block
 * node, which is looked up in /dev/disk and, for a disk that has no agile name, /dev/dsk. */
#include "../core/dispatch.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/pstat.h>
#include <sys/dk.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MEMORY_BLOCK_SIZE (128LL * 1024 * 1024)     /* nominal: memory never goes away */
#define RDISK_DIR "/dev/rdisk"
#define MAX_CPUS 64
#define MAX_DISKS 64

static qga_i64 physmem_bytes(void)
{
    struct pst_static ps;

    if (pstat_getstatic(&ps, sizeof ps, 1, 0) < 0)
        return 0;
    return (qga_i64)ps.physical_memory * (qga_i64)ps.page_size;
}

static int cmd_memory_block_info(const json *args, json **ret, char *err, size_t errlen)
{
    json *o = json_obj();

    (void)args; (void)err; (void)errlen;
    json_obj_set(o, "size", json_int(MEMORY_BLOCK_SIZE));
    *ret = o;
    return 0;
}

static int cmd_memory_blocks(const json *args, json **ret, char *err, size_t errlen)
{
    qga_i64 mem = physmem_bytes(), n, k;
    json *a = json_arr();

    (void)args; (void)err; (void)errlen;
    n = (mem + MEMORY_BLOCK_SIZE - 1) / MEMORY_BLOCK_SIZE;
    if (n < 1)
        n = 1;
    for (k = 0; k < n; k++) {
        json *b = json_obj();

        json_obj_set(b, "phys-index", json_int(k));
        json_obj_set(b, "online", json_bool(1));
        json_obj_set(b, "can-offline", json_bool(0));
        json_arr_add(a, b);
    }
    *ret = a;
    return 0;
}

/* Ticks per processor. HP-UX's kernel time is of a user process (CP_SYS) and of the kernel's own
 * (CP_SSYS): both are "system". CP_WAIT is I/O wait; CP_BLOCK and CP_SWAIT, spinning on a lock, are
 * left out, as Linux has nothing like them. */
static int cmd_cpustats(const json *args, json **ret, char *err, size_t errlen)
{
    struct pst_processor *ps = (struct pst_processor *)qga_xmalloc(MAX_CPUS * sizeof *ps);
    int n, k;
    json *a;

    (void)args;
    n = pstat_getprocessor(ps, sizeof *ps, MAX_CPUS, 0);
    if (n < 0) {
        free(ps);
        return qga_seterr(err, errlen, "pstat_getprocessor failed: %s", strerror(errno));
    }
    a = json_arr();
    for (k = 0; k < n; k++) {
        json *c = json_obj();
        const _T_LONG_T *t = ps[k].psp_cpu_time;

        json_obj_set(c, "type", json_str("linux"));
        json_obj_set(c, "cpu", json_int((qga_i64)ps[k].psp_idx));
        json_obj_set(c, "user", json_int((qga_i64)t[CP_USER]));
        json_obj_set(c, "nice", json_int((qga_i64)t[CP_NICE]));
        json_obj_set(c, "system", json_int((qga_i64)t[CP_SYS] + (qga_i64)t[CP_SSYS]));
        json_obj_set(c, "idle", json_int((qga_i64)t[CP_IDLE]));
        json_obj_set(c, "iowait", json_int((qga_i64)t[CP_WAIT]));
        json_obj_set(c, "irq", json_int((qga_i64)t[CP_INTR]));
        json_arr_add(a, c);
    }
    free(ps);
    *ret = a;
    return 0;
}

/* diskN is a whole disk, diskN_pM a partition of it. Returns 1 for a name that counts, with its
 * whole disk's length in *stem. */
static int disk_node(const char *name, int *partition, size_t *stem)
{
    const char *p = name;

    if (strncmp(p, "disk", 4) != 0)
        return 0;
    p += 4;
    if (*p < '0' || *p > '9')
        return 0;
    while (*p >= '0' && *p <= '9')
        p++;
    *stem = (size_t)(p - name);
    if (*p == '\0') {
        *partition = 0;
        return 1;
    }
    if (p[0] != '_' || p[1] != 'p' || p[2] < '0' || p[2] > '9')
        return 0;
    p += 2;
    while (*p >= '0' && *p <= '9')
        p++;
    *partition = 1;
    return *p == '\0';
}

static int cmd_disks(const json *args, json **ret, char *err, size_t errlen)
{
    DIR *d = opendir(RDISK_DIR);
    struct dirent *e;
    json *a = json_arr();

    (void)args;
    if (!d) {
        json_free(a);
        return qga_seterr(err, errlen, "cannot read %s: %s", RDISK_DIR, strerror(errno));
    }
    while ((e = readdir(d)) != NULL) {
        int part;
        size_t stem;

        if (disk_node(e->d_name, &part, &stem)) {
            char path[300];
            json *o = json_obj(), *deps = json_arr();

            sprintf(path, "%s/%.250s", RDISK_DIR, e->d_name);
            json_obj_set(o, "name", json_str(path));
            json_obj_set(o, "partition", json_bool(part));
            if (part) {
                sprintf(path, "%s/%.*s", RDISK_DIR, (int)(stem < 250 ? stem : 250), e->d_name);
                json_arr_add(deps, json_str(path));
            }
            json_obj_set(o, "dependencies", deps);
            json_arr_add(a, o);
        }
    }
    closedir(d);
    *ret = a;
    return 0;
}

/* The node in dir whose device number is major, minor; 0 and out filled, or -1. */
static int name_of_dev(const char *dir, long major_, long minor_, char *out, size_t outlen)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int found = -1;

    if (!d)
        return -1;
    while (found != 0 && (e = readdir(d)) != NULL) {
        char path[300];
        struct stat st;

        if (e->d_name[0] == '.' || strlen(dir) + strlen(e->d_name) + 2 > sizeof path)
            continue;
        sprintf(path, "%s/%s", dir, e->d_name);
        if (stat(path, &st) == 0 && S_ISBLK(st.st_mode) &&
            (long)major(st.st_rdev) == major_ && (long)minor(st.st_rdev) == minor_ &&
            strlen(path) + 1 < outlen) {
            /* the raw node of the same name, which is what guest-get-disks lists */
            sprintf(out, "%s/%s", strcmp(dir, "/dev/disk") == 0 ? RDISK_DIR : "/dev/rdsk", e->d_name);
            found = 0;
        }
    }
    closedir(d);
    return found;
}

static qga_i64 msec(const struct __psttime *t)
{
    return (qga_i64)t->pst_sec * 1000 + (qga_i64)t->pst_usec / 1000;
}

static int cmd_diskstats(const json *args, json **ret, char *err, size_t errlen)
{
    struct pst_diskinfo *di = (struct pst_diskinfo *)qga_xmalloc(MAX_DISKS * sizeof *di);
    int n, k, agile = access(RDISK_DIR, F_OK) == 0;
    json *a;

    (void)args;
    n = pstat_getdisk(di, sizeof *di, MAX_DISKS, 0);
    if (n < 0) {
        free(di);
        return qga_seterr(err, errlen, "pstat_getdisk failed: %s", strerror(errno));
    }
    a = json_arr();
    for (k = 0; k < n; k++) {
        char name[320];
        json *o, *m;
        long ma = (long)di[k].psd_dev.psd_major, mi = (long)di[k].psd_dev.psd_minor;

        /* 11i v3 counts a disk under its agile device and again under its legacy one (cXtYdZ),
         * with the same numbers: the legacy one is left out where there are agile names. */
        if (name_of_dev("/dev/disk", ma, mi, name, sizeof name) != 0) {
            if (agile)
                continue;
            if (name_of_dev("/dev/dsk", ma, mi, name, sizeof name) != 0)
                sprintf(name, "%ld:%ld", ma, mi);
        }
        o = json_obj();
        m = json_obj();
        /* The byte counters read 0 on 11.31 under QEMU while the I/O counters move: then they are
         * not reported, rather than reported as nothing read. */
        if (di[k].psd_dkbyteread || di[k].psd_dkbytewrite) {
            json_obj_set(m, "read-sectors", json_int((qga_i64)di[k].psd_dkbyteread / 512));
            json_obj_set(m, "write-sectors", json_int((qga_i64)di[k].psd_dkbytewrite / 512));
        }
        json_obj_set(m, "read-ios", json_int((qga_i64)di[k].psd_dkread));
        json_obj_set(m, "write-ios", json_int((qga_i64)di[k].psd_dkwrite));
        json_obj_set(m, "weight-ticks", json_int(msec(&di[k].psd_dkresp)));
        json_obj_set(m, "ios-pgr", json_int((qga_i64)di[k].psd_dkqlen_curr));
        json_obj_set(m, "total-ticks", json_int(msec(&di[k].psd_dkresp) - msec(&di[k].psd_dkwait)));
        json_obj_set(o, "name", json_str(name));
        json_obj_set(o, "stats", m);
        json_arr_add(a, o);
    }
    free(di);
    *ret = a;
    return 0;
}

void qga_hw_register(void)
{
    qga_register("guest-get-memory-block-info", cmd_memory_block_info);
    qga_register("guest-get-memory-blocks", cmd_memory_blocks);
    qga_register("guest-get-cpustats", cmd_cpustats);
    qga_register("guest-get-disks", cmd_disks);
    qga_register("guest-get-diskstats", cmd_diskstats);
}
