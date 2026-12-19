/*
 * The IRIX agent's guest-only parts, stood in for so that the rest builds and runs on the host:
 * commands/hw.c and system.c need IRIX's headers; freeze.c (xfs_freeze), user.c (/etc/shadow)
 * and install.c (/etc/init.d) would change the machine they run on. They register nothing here,
 * and are tested in the guest (irix/selftest.c, irix/tests/iris). commands/listeners.c is built,
 * and runs a netstat the host does not have: its request fails, later, as it would in a guest whose
 * netstat could not be run.
 */
#include "core/dispatch.h"
#include "install.h"

void qga_hw_register(void) {}
void qga_system_register(void) {}
void qga_freeze_register(void) {}
void qga_user_register(void) {}

int guest_interfaces_fail = 0;      /* test_agent.c: the next call fails */

int qga_network_interfaces(json **ret, char *err, size_t errlen)
{
    if (guest_interfaces_fail) {
        guest_interfaces_fail = 0;
        return qga_seterr(err, errlen, "no interfaces here");
    }
    *ret = json_arr();
    return 0;
}

int qga_daemonize(const char *pidfile) { (void)pidfile; return -1; }
int qga_install(void) { return 1; }
int qga_uninstall(void) { return 1; }
void qga_print_rc_script(void) {}
