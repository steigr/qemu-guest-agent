/* install.c - --daemon, --install and --uninstall on AIX: the binary in /usr/sbin, started by init
 * from /etc/inittab (mkitab, chitab, rmitab), which starts it again when it ends.
 *
 * The installp fileset (ci/build-package.sh) puts the binary in place itself and runs --install from
 * its configuration script, and --uninstall from its unconfiguration script, so that both ways
 * leave the same system. */
#include "install.h"

#include "core/dispatch.h"
#include "core/util.h"

#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int qga_daemonize(const char *pidfile)
{
    pid_t pid = fork();
    int fd;
    FILE *fp;

    if (pid < 0)
        return -1;
    if (pid > 0)
        _exit(0);
    setsid();
    chdir("/");
    fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        dup2(fd, 0);
        dup2(fd, 1);
        dup2(fd, 2);
        if (fd > 2)
            close(fd);
    }
    fp = fopen(pidfile, "w");
    if (fp) {
        fprintf(fp, "%d\n", (int)getpid());
        fclose(fp);
    }
    return 0;
}

/* Runs a command line with /bin/sh; returns its exit status, or -1. */
static int sh(const char *cmd)
{
    int st = system(cmd);

    if (st == -1 || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st);
}

static int copy_self(void)
{
    FILE *in, *out;
    char buf[8192], tmp[64];
    size_t n;

    if (strcmp(qga_self_path, QGA_BIN) == 0)
        return 0;                       /* installp put it there: nothing to copy */
    in = fopen(qga_self_path, "r");
    if (!in) {
        printf("error: cannot read %s\n", qga_self_path);
        return -1;
    }
    /* A new file in the old one's place: the old one may be running. */
    sprintf(tmp, "%s.new", QGA_BIN);
    out = fopen(tmp, "w");
    if (!out) {
        printf("error: cannot write %s: %s\n", tmp, strerror(errno));
        fclose(in);
        return -1;
    }
    while ((n = fread(buf, 1, sizeof buf, in)) > 0)
        fwrite(buf, 1, n, out);
    fclose(in);
    if (fclose(out) != 0 || chmod(tmp, 0755) != 0 || rename(tmp, QGA_BIN) != 0) {
        printf("error: installing %s failed: %s\n", QGA_BIN, strerror(errno));
        unlink(tmp);
        return -1;
    }
    chown(QGA_BIN, 0, 0);
    printf("installed %s\n", QGA_BIN);
    return 0;
}

/* Ends the agent init runs: the process that wrote the pid file, if it is not this one. init starts
 * the entry's command again, which is how a new binary takes over. */
static void stop_running(void)
{
    FILE *fp = fopen(QGA_PIDFILE, "r");
    long pid = 0;

    if (!fp)
        return;
    if (fscanf(fp, "%ld", &pid) != 1)
        pid = 0;
    fclose(fp);
    if (pid > 1 && pid != (long)getpid() && kill((pid_t)pid, SIGTERM) == 0)
        printf("stopped the running agent (%ld)\n", pid);
}

/* dompteur's Go agent, as dompteur's customize.sh installed it before this package: an inittab
 * entry "dompteur" running /opt/dompteur/aix-guest-agent on the same port. Two agents on one port
 * take each other's bytes, so it goes. */
static void replace_go_agent(void)
{
    if (sh("/usr/sbin/lsitab dompteur 2>/dev/null | grep aix-guest-agent >/dev/null") != 0)
        return;
    sh("/usr/sbin/rmitab dompteur");
    sh("ps -e -o pid,comm | awk '$2 == \"aix-guest-agent\" { print $1 }' | xargs kill 2>/dev/null");
    printf("removed dompteur's aix-guest-agent from /etc/inittab and stopped it\n");
}

int qga_install(void)
{
    const char *verb;
    char cmd[512];

    if (geteuid() != 0) {
        printf("error: --install needs root\n");
        return 1;
    }
    if (copy_self() != 0)
        return 1;
    replace_go_agent();
    if (sh("/usr/sbin/lsitab " QGA_INITTAB_ID " >/dev/null 2>&1") == 0) {
        verb = "chitab";
        sprintf(cmd, "/usr/sbin/chitab '%s'", QGA_INITTAB_ENTRY);
    } else if (sh("/usr/sbin/lsitab rctcpip >/dev/null 2>&1") == 0) {
        verb = "mkitab";
        sprintf(cmd, "/usr/sbin/mkitab -i rctcpip '%s'", QGA_INITTAB_ENTRY);
    } else {
        verb = "mkitab";
        sprintf(cmd, "/usr/sbin/mkitab '%s'", QGA_INITTAB_ENTRY);
    }
    if (sh(cmd) != 0) {
        printf("error: %s failed\n", verb);
        return 1;
    }
    stop_running();
    /* init reads its table again, and starts the entry if it is not running. */
    sh("/usr/sbin/init q");
    printf("%s: %s\n", verb, QGA_INITTAB_ENTRY);
    return 0;
}

int qga_uninstall(void)
{
    if (geteuid() != 0) {
        printf("error: --uninstall needs root\n");
        return 1;
    }
    /* The entry first, so that init does not start the agent again once it is stopped. */
    if (sh("/usr/sbin/lsitab " QGA_INITTAB_ID " >/dev/null 2>&1") == 0 &&
        sh("/usr/sbin/rmitab " QGA_INITTAB_ID) != 0) {
        printf("error: rmitab %s failed\n", QGA_INITTAB_ID);
        return 1;
    }
    stop_running();
    unlink(QGA_PIDFILE);
    if (strcmp(qga_self_path, QGA_BIN) != 0 && unlink(QGA_BIN) == 0)
        printf("removed %s\n", QGA_BIN);
    printf("removed the inittab entry %s\n", QGA_INITTAB_ID);
    return 0;
}
