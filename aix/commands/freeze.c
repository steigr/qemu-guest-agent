/* freeze.c - guest-fsfreeze-*: JFS2's own freeze, fscntl(FSCNTL_FREEZE), on every local read-write
 * JFS2 filesystem (or those of the list), after the optional hook and a sync. What chfs -a freeze=
 * does, without running chfs from a filesystem that may already be frozen.
 *
 * JFS2 wants a timeout, after which it thaws the filesystem itself: FREEZE_SECONDS, so that a host
 * that never thaws does not leave the guest frozen for good. The agent goes on refusing
 * file/exec/time/shutdown commands until guest-fsfreeze-thaw all the same, and its log stays paused
 * (a write to a frozen filesystem blocks, and a blocked agent cannot thaw). */
#include "../core/dispatch.h"

#include <sys/types.h>
#include <sys/fscntl.h>
#include <sys/vfs.h>
#include <sys/vmount.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HOOK "/etc/qemu/fsfreeze-hook"
#define FREEZE_SECONDS 600
#define MAX_FROZEN 64

char *qga_mounts(int *count);                           /* system.c */
const char *qga_vmount_str(struct vmount *vm, int which);

static int frozen_vfs[MAX_FROZEN];
static int nfrozen = 0;

static void run_hook(const char *verb)
{
    pid_t pid;
    int st;

    if (access(HOOK, X_OK) != 0)
        return;
    pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);

        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            dup2(dn, 2);
        }
        execl(HOOK, HOOK, verb, (char *)NULL);
        _exit(127);
    }
    if (pid > 0)
        waitpid(pid, &st, 0);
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

static void thaw_all(void)
{
    /* The other way round: the root, frozen last, first. */
    while (nfrozen > 0) {
        nfrozen--;
        if (fscntl(frozen_vfs[nfrozen], FSCNTL_THAW, NULL, 0) != 0)
            qga_log("thawing vfs %d: %s", frozen_vfs[nfrozen], strerror(errno));
    }
}

static int do_freeze(const json *list, json **ret, char *err, size_t errlen)
{
    int n, k, pass;
    char *buf, *p;

    if (qga_frozen)
        return qga_seterr(err, errlen, "the filesystems are already frozen");
    buf = qga_mounts(&n);
    if (!buf)
        return qga_seterr(err, errlen, "mntctl failed: %s", strerror(errno));

    run_hook("freeze");
    sync();
    qga_log("freezing");
    qga_log_pause(1);
    nfrozen = 0;
    /* Two passes: every other filesystem, then the root, so that what freezing needs of it is done
     * before it is frozen. */
    for (pass = 0; pass < 2; pass++) {
        for (k = 0, p = buf; k < n; k++, p += ((struct vmount *)p)->vmt_length) {
            struct vmount *vm = (struct vmount *)p;
            const char *mnt = qga_vmount_str(vm, VMT_STUB);
            int is_root = strcmp(mnt, "/") == 0;

            if (vm->vmt_gfstype != MNT_JFS2 || (vm->vmt_flags & (MNT_READONLY | MNT_REMOTE)) ||
                !selected(list, mnt) || is_root != pass)
                continue;
            if (nfrozen == MAX_FROZEN ||
                fscntl(vm->vmt_vfsnumber, FSCNTL_FREEZE, (char *)(long)FREEZE_SECONDS, 0) != 0) {
                int e = errno;

                thaw_all();
                qga_log_pause(0);
                free(buf);
                run_hook("thaw");
                return qga_seterr(err, errlen, "freezing %s: %s", mnt,
                                  nfrozen == MAX_FROZEN ? "too many filesystems" : strerror(e));
            }
            frozen_vfs[nfrozen++] = vm->vmt_vfsnumber;
        }
    }
    free(buf);
    qga_frozen = 1;
    *ret = json_int(nfrozen);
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
    int count = nfrozen;

    (void)args; (void)err; (void)errlen;
    if (qga_frozen) {
        thaw_all();
        qga_log_pause(0);
        qga_log("thawed %d filesystems", count);
        run_hook("thaw");
    }
    *ret = json_int(qga_frozen ? count : 0);
    qga_frozen = 0;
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
