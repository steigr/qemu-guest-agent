/*
 * The IRIX agent's guest-only parts, stood in for so that the rest builds and runs on the host:
 * commands/hw.c and system.c need IRIX's headers; freeze.c (xfs_freeze), user.c (/etc/shadow)
 * and install.c (/etc/init.d) would change the machine they run on. They register nothing here,
 * and are tested in the guest (irix/selftest.c, irix/tests/iris).
 */
#include "core/dispatch.h"
#include "install.h"

void qga_hw_register(void) {}
void qga_system_register(void) {}
void qga_freeze_register(void) {}
void qga_user_register(void) {}

int qga_daemonize(const char *pidfile) { (void)pidfile; return -1; }
int qga_install(void) { return 1; }
int qga_uninstall(void) { return 1; }
void qga_print_rc_script(void) {}
