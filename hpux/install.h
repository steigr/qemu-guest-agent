#ifndef QGA_INSTALL_H
#define QGA_INSTALL_H

#define QGA_DEFAULT_LOG "/var/adm/qemu-guest-agent.log"
#define QGA_PIDFILE "/var/run/qemu-guest-agent.pid"

/* Detaches from the terminal (fork, setsid, chdir /, stdio to /dev/null) and writes pidfile. */
int qga_daemonize(const char *pidfile);

/* Installs the binary into /opt/qemu-guest-agent/bin, /sbin/init.d/qemu-guest-agent with its links
 * in /sbin/rc3.d and /sbin/rc2.d, and /etc/rc.config.d/qemu-guest-agent unless there is one. Returns
 * 0 on success. Re-running upgrades in place. The SD-UX package installs the same files. */
int qga_install(void);
int qga_uninstall(void);

/* The rc script and the rc.config.d file --install writes, for a package to carry. */
void qga_print_rc_script(void);
void qga_print_rc_config(void);

#endif
