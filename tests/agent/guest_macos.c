/*
 * The Mac OS X agent's guest-only parts, stood in for so that the rest builds and runs on the
 * host: commands/hw.c, system.c and freeze.c need Darwin's headers or change the machine they run
 * on, as user.c (dscl, niutil) and install.c (/Library/StartupItems, LaunchDaemons) does, and transport/vsock.c is an IOKit
 * user client. Commands register nothing here; vsock fails with ENXIO, as it does on a guest
 * without the device. They are tested in the guest (macos/selftest.c).
 */
#include "core/dispatch.h"
#include "install.h"
#include "transport/vsock.h"

#include <errno.h>

void qga_hw_register(void) {}
void qga_system_register(void) {}
void qga_freeze_register(void) {}
void qga_user_register(void) {}
int qga_hw_have_iokit(void) { return 0; }

int qga_network_interfaces(json **ret, char *err, size_t errlen)
{
    (void)ret;
    return qga_seterr(err, errlen, "no interfaces on the host build");
}

int qga_daemonize(const char *pidfile) { (void)pidfile; return -1; }
int qga_install(void) { return 1; }
int qga_uninstall(void) { return 1; }

int qv_listen(unsigned int port) { (void)port; errno = ENXIO; return -1; }
int qv_accept(int l) { (void)l; errno = ENXIO; return -1; }
int qv_read(int h, void *buf, size_t n) { (void)h; (void)buf; (void)n; errno = ENXIO; return -1; }
int qv_write(int h, const void *b, size_t n) { (void)h; (void)b; (void)n; errno = ENXIO; return -1; }
void qv_close(int h) { (void)h; }
int qv_local_cid(unsigned int *hi, unsigned int *lo) { (void)hi; (void)lo; errno = ENXIO; return -1; }
int qv_poll(int h, unsigned int *r, unsigned int *f) { (void)h; (void)r; (void)f; errno = ENXIO; return -1; }
