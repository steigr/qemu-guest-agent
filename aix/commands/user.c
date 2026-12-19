/* user.c - guest-set-user-password, with AIX's chpasswd: "user:password" on its stdin, -e when the
 * password is already crypted, and -c so that the password does not have to be changed at the next
 * login (chpasswd otherwise sets ADMCHG, as an administrator's password change does). */
#include "../core/base64.h"
#include "../core/dispatch.h"

#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHPASSWD "/usr/bin/chpasswd"

static int valid_name(const char *u)
{
    if (!*u || strlen(u) > 255)
        return 0;
    for (; *u; u++)
        if (!((*u >= 'a' && *u <= 'z') || (*u >= 'A' && *u <= 'Z') || (*u >= '0' && *u <= '9') ||
              *u == '.' || *u == '_' || *u == '-'))
            return 0;
    return 1;
}

/* Runs chpasswd with line on its stdin; returns its exit status, or -1. */
static int chpasswd(int crypted, const char *line, size_t len)
{
    int in[2], st;
    pid_t pid;
    void (*old)(int);

    if (pipe(in) < 0)
        return -1;
    pid = fork();
    if (pid < 0) {
        close(in[0]);
        close(in[1]);
        return -1;
    }
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);

        dup2(in[0], 0);
        if (dn >= 0) {
            dup2(dn, 1);
            dup2(dn, 2);
        }
        close(in[1]);
        if (crypted)
            execl(CHPASSWD, "chpasswd", "-e", "-c", (char *)NULL);
        else
            execl(CHPASSWD, "chpasswd", "-c", (char *)NULL);
        _exit(127);
    }
    close(in[0]);
    old = signal(SIGPIPE, SIG_IGN);
    while (len > 0) {
        ssize_t n = write(in[1], line, len);

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        line += n;
        len -= (size_t)n;
    }
    close(in[1]);
    signal(SIGPIPE, old);
    if (waitpid(pid, &st, 0) < 0)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int cmd_set_password(const json *args, json **ret, char *err, size_t errlen)
{
    const char *user = NULL, *b64 = NULL;
    int crypted = 0, rc;
    sbuf pw, line;

    (void)ret;
    if (qga_need_str(args, "username", &user, err, errlen) ||
        qga_need_str(args, "password", &b64, err, errlen) ||
        qga_opt_bool(args, "crypted", &crypted, err, errlen))
        return 1;
    if (!valid_name(user) || !getpwnam(user))
        return qga_seterr(err, errlen, "no such user '%s'", user);
    sb_init(&pw);
    if (base64_decode(b64, strlen(b64), &pw) != 0 || memchr(pw.p ? pw.p : "", '\0', pw.len) ||
        memchr(pw.p ? pw.p : "", '\n', pw.len)) {
        sb_free(&pw);
        return qga_seterr(err, errlen, "invalid base64 in 'password'");
    }
    sb_init(&line);
    sb_puts(&line, user);
    sb_putc(&line, ':');
    sb_append(&line, pw.p ? pw.p : "", pw.len);
    sb_putc(&line, '\n');
    rc = chpasswd(crypted, line.p, line.len);
    memset(pw.p ? pw.p : "", 0, pw.len);
    memset(line.p, 0, line.len);
    sb_free(&pw);
    sb_free(&line);
    if (rc != 0)
        return qga_seterr(err, errlen, "failed to set the password: chpasswd exited with %d", rc);
    return 0;
}

void qga_user_register(void)
{
    qga_register_ex("guest-set-user-password", cmd_set_password, QGA_BLOCK_FROZEN);
}
