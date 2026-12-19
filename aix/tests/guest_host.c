/*
 * The AIX agent's guest-only parts, stood in for so that the rest builds and runs on a Linux or
 * macOS host: commands/system.c, hw.c and freeze.c need AIX's headers (libperfstat, mntctl,
 * fscntl), user.c runs chpasswd, and install.c edits /etc/inittab. Their commands are not
 * registered here; they are tested in the guest, by --self-test (selftest.c).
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
