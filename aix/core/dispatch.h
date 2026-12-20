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

/* guest-request-part: a request too long for the channel, in lines that are not. AIX's console
 * driver hangs the port for good once some 4 KB have come and not been read, so the host sends no
 * line longer than that, and a longer request as parts: {"data": base64 of the next piece of the
 * request's own line, "first": bool, "last": bool}. Every part but the last is answered with {},
 * the last with the whole request's reply. qga_handle puts them together. */
#define QGA_REQUEST_PART "guest-request-part"
#define QGA_REQUEST_MAX (1024 * 1024)   /* a request put together from parts, at most */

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

/* Applets: the agent re-executes itself to stand in for tools AIX does not have (stat(1)). */
extern char qga_self_path[1024];    /* absolute path of this binary, set by main() */
int qga_applet_stat(int argc, char **argv);

#endif
