/* hw.c - memory blocks, CPU statistics, disks and disk statistics, from AIX's libperfstat.
 *
 * The Linux-shaped replies are filled with what perfstat provides; fields it cannot provide are
 * left out (the schema marks them optional) rather than invented. */
#include "../core/dispatch.h"

#include <sys/types.h>
#include <errno.h>
#include <libperfstat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MEMORY_BLOCK_SIZE (256LL * 1024 * 1024)     /* nominal: memory never goes away */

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
    perfstat_memory_total_t m;
    qga_i64 mem, n, k;
    json *a;

    (void)args;
    if (perfstat_memory_total(NULL, &m, sizeof m, 1) != 1)
        return qga_seterr(err, errlen, "perfstat_memory_total failed: %s", strerror(errno));
    mem = (qga_i64)m.real_total * 4096;             /* in 4 KB pages */
    n = (mem + MEMORY_BLOCK_SIZE - 1) / MEMORY_BLOCK_SIZE;
    if (n < 1)
        n = 1;
    a = json_arr();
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

static int cmd_cpustats(const json *args, json **ret, char *err, size_t errlen)
{
    perfstat_id_t first;
    perfstat_cpu_t *cpu;
    int n, k;
    json *a;

    (void)args;
    n = perfstat_cpu(NULL, NULL, sizeof *cpu, 0);
    if (n <= 0)
        return qga_seterr(err, errlen, "perfstat_cpu failed: %s", strerror(errno));
    cpu = (perfstat_cpu_t *)qga_xmalloc((size_t)n * sizeof *cpu);
    strcpy(first.name, FIRST_CPU);
    n = perfstat_cpu(&first, cpu, sizeof *cpu, n);
    if (n <= 0) {
        free(cpu);
        return qga_seterr(err, errlen, "perfstat_cpu failed: %s", strerror(errno));
    }
    a = json_arr();
    for (k = 0; k < n; k++) {
        json *c = json_obj();

        json_obj_set(c, "type", json_str("linux"));
        json_obj_set(c, "cpu", json_int(k));
        json_obj_set(c, "user", json_int((qga_i64)cpu[k].user));
        json_obj_set(c, "system", json_int((qga_i64)cpu[k].sys));
        json_obj_set(c, "idle", json_int((qga_i64)cpu[k].idle));
        json_obj_set(c, "iowait", json_int((qga_i64)cpu[k].wait));
        json_arr_add(a, c);
    }
    free(cpu);
    *ret = a;
    return 0;
}

/* The disks perfstat knows (hdiskN), malloc'd, with their count in *count; NULL on failure. */
static perfstat_disk_t *disks(int *count)
{
    perfstat_id_t first;
    perfstat_disk_t *d;
    int n = perfstat_disk(NULL, NULL, sizeof *d, 0);

    if (n < 0)
        return NULL;
    d = (perfstat_disk_t *)qga_xmalloc((size_t)(n + 1) * sizeof *d);
    if (n == 0) {
        *count = 0;
        return d;
    }
    strcpy(first.name, FIRST_DISK);
    n = perfstat_disk(&first, d, sizeof *d, n);
    if (n < 0) {
        free(d);
        return NULL;
    }
    *count = n;
    return d;
}

static int cmd_disks(const json *args, json **ret, char *err, size_t errlen)
{
    int n, k;
    perfstat_disk_t *d = disks(&n);
    json *a;

    (void)args;
    if (!d)
        return qga_seterr(err, errlen, "perfstat_disk failed: %s", strerror(errno));
    a = json_arr();
    for (k = 0; k < n; k++) {
        char path[IDENTIFIER_LENGTH + 8];
        json *o = json_obj();

        sprintf(path, "/dev/%s", d[k].name);
        json_obj_set(o, "name", json_str(path));
        json_obj_set(o, "partition", json_bool(0));
        json_obj_set(o, "slaves", json_arr());
        json_arr_add(a, o);
    }
    free(d);
    *ret = a;
    return 0;
}

static int cmd_diskstats(const json *args, json **ret, char *err, size_t errlen)
{
    int n, k;
    perfstat_disk_t *d = disks(&n);
    json *a;

    (void)args;
    if (!d)
        return qga_seterr(err, errlen, "perfstat_disk failed: %s", strerror(errno));
    a = json_arr();
    for (k = 0; k < n; k++) {
        char path[IDENTIFIER_LENGTH + 8];
        json *o = json_obj(), *m = json_obj();
        qga_i64 bsize = d[k].bsize ? (qga_i64)d[k].bsize : 512;
        qga_i64 rx = (qga_i64)d[k].__rxfers;

        /* Blocks of bsize bytes; sectors are 512. xfers counts both ways, __rxfers the reads. */
        json_obj_set(m, "read-sectors", json_int((qga_i64)d[k].rblks * bsize / 512));
        json_obj_set(m, "write-sectors", json_int((qga_i64)d[k].wblks * bsize / 512));
        json_obj_set(m, "read-ios", json_int(rx));
        json_obj_set(m, "write-ios", json_int((qga_i64)d[k].xfers - rx));
        sprintf(path, "/dev/%s", d[k].name);
        json_obj_set(o, "name", json_str(path));
        json_obj_set(o, "stats", m);
        json_arr_add(a, o);
    }
    free(d);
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
