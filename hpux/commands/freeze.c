/* freeze.c - guest-fsfreeze-*. On HP-UX this is a sync, not a freeze: VxFS freezes through its
 * VX_FREEZE ioctl, which needs OnlineJFS, and the Base OE has no tool for it; HFS has no freeze at all.
 * So every local read-write VxFS and HFS filesystem is synced after the optional hook, and counted,
 * and the agent refuses file/exec/time/shutdown commands until thaw, so an orchestrator's snapshot
 * window is not disturbed by us. The other processes of the guest go on writing. */
#include "../core/dispatch.h"

#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <mntent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HOOK "/etc/qemu/fsfreeze-hook"

static int frozen_count = 0;

static int run_quiet(const char *path, const char *a1, const char *a2)
{
    pid_t pid;
    int st;

    pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);

        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            dup2(dn, 2);
        }
        execl(path, path, a1, a2, (char *)NULL);
        _exit(127);
    }
    if (waitpid(pid, &st, 0) < 0)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void run_hook(const char *verb)
{
    if (access(HOOK, X_OK) == 0)
        run_quiet(HOOK, verb, NULL);
}

static int selected(const json *list, const char *mnt)
{
    size_t k;

    if (!list)
        return 1;
    for (k = 0; k < list->n; k++)
        if (list->items[k]->type == J_STR && strcmp(list->items[k]->s, mnt) == 0)
            return 1;
    return 0;
}

static int do_freeze(const json *list, json **ret, char *err, size_t errlen)
{
    FILE *fp;
    struct mntent *m;
    int count = 0;

    if (qga_frozen)
        return qga_seterr(err, errlen, "the filesystems are already frozen");
    fp = setmntent(MNT_MNTTAB, "r");
    if (!fp)
        return qga_seterr(err, errlen, "cannot read %s: %s", MNT_MNTTAB, strerror(errno));
    run_hook("freeze");
    sync();
    while ((m = getmntent(fp)) != NULL) {
        if ((strcmp(m->mnt_type, "vxfs") != 0 && strcmp(m->mnt_type, "hfs") != 0) ||
            hasmntopt(m, MNTOPT_RO) || !selected(list, m->mnt_dir))
            continue;
        count++;
    }
    endmntent(fp);
    qga_log_pause(1);
    qga_frozen = 1;
    frozen_count = count;
    *ret = json_int(count);
    return 0;
}

static int cmd_freeze(const json *args, json **ret, char *err, size_t errlen)
{
    (void)args;
    return do_freeze(NULL, ret, err, errlen);
}

static int cmd_freeze_list(const json *args, json **ret, char *err, size_t errlen)
{
    const json *l = args ? json_obj_get(args, "mountpoints") : NULL;

    if (l && l->type != J_ARR)
        return qga_seterr(err, errlen, "Invalid parameter type for 'mountpoints', expected: array");
    return do_freeze(l, ret, err, errlen);
}

static int cmd_thaw(const json *args, json **ret, char *err, size_t errlen)
{
    (void)args; (void)err; (void)errlen;
    if (qga_frozen) {
        qga_log_pause(0);
        run_hook("thaw");
    }
    *ret = json_int(qga_frozen ? frozen_count : 0);
    qga_frozen = 0;
    frozen_count = 0;
    return 0;
}

static int cmd_status(const json *args, json **ret, char *err, size_t errlen)
{
    (void)args; (void)err; (void)errlen;
    *ret = json_str(qga_frozen ? "frozen" : "thawed");
    return 0;
}

void qga_freeze_register(void)
{
    qga_register("guest-fsfreeze-status", cmd_status);
    qga_register("guest-fsfreeze-freeze", cmd_freeze);
    qga_register("guest-fsfreeze-freeze-list", cmd_freeze_list);
    qga_register("guest-fsfreeze-thaw", cmd_thaw);
}
