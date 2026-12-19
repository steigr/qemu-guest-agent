#ifndef QGA_INSTALL_H
#define QGA_INSTALL_H

/* Where the agent lives on AIX, as --install and the installp fileset (ci/build-package.sh) put it. */
#define QGA_BIN "/usr/sbin/qemu-guest-agent"
#define QGA_DEFAULT_LOG "/var/adm/qemu-guest-agent.log"
#define QGA_PIDFILE "/etc/qemu-guest-agent.pid"

/* init starts the agent and starts it again when it ends. After the network's own start (mkitab -i
 * rctcpip), not after everything else: a new system's first start is busy for minutes. */
#define QGA_INITTAB_ID "qemuga"
#define QGA_INITTAB_ENTRY QGA_INITTAB_ID ":2:respawn:" QGA_BIN " --log " QGA_DEFAULT_LOG

/* Detaches from the terminal (fork, setsid, chdir /, stdio to /dev/null) and writes pidfile. */
int qga_daemonize(const char *pidfile);

/* Copies this binary to QGA_BIN and puts QGA_INITTAB_ENTRY into /etc/inittab, which starts it.
 * Re-running upgrades in place. --uninstall takes both away. Returns 0 on success. */
int qga_install(void);
int qga_uninstall(void);

#endif
