/* dispatch.h - QGA command registry and request/response handling. */
#ifndef QGA_DISPATCH_H
#define QGA_DISPATCH_H

#include "json.h"

#include <sys/types.h>
#include <sys/time.h>
#include <unistd.h>

#define QGA_VERSION "0.2.0"

/* Handler contract: return 0 and optionally set *ret (NULL means `{}`), or
 * return non-zero after writing a message to err (reported as GenericError).
 * args is the request's "arguments" object, or NULL if absent. */
typedef int (*qga_handler)(const json *args, json **ret, char *err, size_t errlen);

#define QGA_BLOCK_FROZEN 2  /* refused while guest-fsfreeze-freeze is in effect */
#define QGA_NOREPLY 1   /* success-response: false (guest-shutdown): send nothing on success */

void qga_register(const char *name, qga_handler fn);
void qga_register_ex(const char *name, qga_handler fn, int flags);
int qga_command_noreply(size_t i);
size_t qga_ncommands(void);
const char *qga_command_name(size_t i);

/* guest-sync-delimited: prefix the next response with a 0xFF byte. */
void qga_request_delimiter(void);

/* A part of a request may carry "crc32", the CRC-32 (IEEE, as Go's crc32.ChecksumIEEE) of what its
 * "data" decodes to, an integer from 0 to 4294967295. A part whose bytes do not match it is refused
 * with a description that starts QGA_PART_CHECKSUM_ERR, as is a part without one once an earlier part
 * of the same request had one. guest-info lists the checksums the agent checks under
 * QGA_PART_CHECKSUMS: an agent ignores arguments it does not know, so that is how a host tells. */
#define QGA_PART_CHECKSUMS "request-part-checksums"
#define QGA_PART_CHECKSUM_ERR "part checksum"

/* Handles one request line (no trailing newline) and appends the complete
 * response, including the trailing '\n', to out. */
void qga_handle(const char *line, size_t len, sbuf *out);

/* Argument helpers: return 0 on success, else 1 with a QGA-style message in err. */
int qga_need_int(const json *args, const char *key, qga_i64 *out, char *err, size_t errlen);
int qga_need_str(const json *args, const char *key, const char **out, char *err, size_t errlen);
int qga_opt_int(const json *args, const char *key, qga_i64 *out, char *err, size_t errlen);
int qga_opt_str(const json *args, const char *key, const char **out, char *err, size_t errlen);
int qga_opt_bool(const json *args, const char *key, int *out, char *err, size_t errlen);

/* Background work for commands that outlive their request (guest-exec). fill adds
 * descriptors to wait for; service runs after every select() wakeup or timeout. */
typedef struct {
    void (*fill)(fd_set *r, fd_set *w, int *maxfd);
    void (*service)(void);
} qga_poller;

void qga_add_poller(const qga_poller *p);
void qga_poll_fill(fd_set *r, fd_set *w, int *maxfd);
void qga_poll_service(void);

extern int qga_frozen;              /* set by commands/freeze.c */

void qga_protocol_register(void);   /* commands/protocol.c */
void qga_file_register(void);       /* commands/file.c */
void qga_exec_register(void);       /* commands/exec.c */
extern int qga_exec_strict;         /* exec failure fails guest-exec instead of exit code 127 */
void qga_system_register(void);     /* commands/system.c */
void qga_hw_register(void);         /* commands/hw.c: memory, cpustats, disks */
void qga_freeze_register(void);     /* commands/freeze.c */
void qga_ssh_register(void);        /* commands/ssh.c */
void qga_user_register(void);       /* commands/user.c */
void qga_netstat_register(void);    /* commands/netstat.c */
void qga_dispatch_register(void);   /* core/dispatch.c: guest-request-part */
int  qga_network_interfaces(json **ret, char *err, size_t errlen);  /* commands/system.c */

/* Applets: the agent re-executes itself to stand in for tools HP-UX does not have. */
extern char qga_self_path[1024];    /* absolute path of this binary, set by main() */
int qga_applet_stat(int argc, char **argv);
int qga_applet_netstat(int argc, char **argv);      /* commands/netstat.c */
int qga_netstat_native(void);                       /* this build can answer without netstat */
int qga_netstat_args_match(int argc, char **argv);  /* -an -f inet or -an -f inet6 */
/* script with each such netstat command replaced by self's applet, malloc'd; NULL if it has none. */
char *qga_netstat_rewrite(const char *script, const char *self);

#endif
