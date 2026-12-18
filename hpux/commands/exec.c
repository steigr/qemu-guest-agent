/* exec.c - guest-exec / guest-exec-status: fork + execvp, pipe capture, waitpid; and sessions:
 * guest-exec with "stream", "stdin" or "tty", read as it runs with guest-exec-read, fed with
 * guest-exec-input, and steered with guest-exec-resize and guest-exec-signal.
 *
 * Children run asynchronously. Their pipes are non-blocking and are serviced from the
 * agent's select loop (qga_poller), so a chatty child never stalls on a full pipe.
 *
 * A session is what `docker exec -it` and `kubectl exec -it` are, over a channel that only knows
 * request and reply: the host polls guest-exec-read for what the command wrote since the last read,
 * and sends what its user types with guest-exec-input. A session's output is not truncated but held
 * back: a buffer that is full is not read into, so a command that writes faster than the host reads
 * waits in write(2), as it would on a terminal. With "tty" the command runs on a pseudo-terminal of
 * its own, as the leader of a new session with it for its controlling terminal, and stdin, stdout
 * and stderr all that one; without, it gets pipes and a process group of its own, so that a signal
 * reaches what it started too. A session whose host stops reading for SESSION_ORPHAN seconds is
 * hung up, and killed SESSION_KILL seconds later. */
#include "../core/base64.h"
#include "../core/dispatch.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* 64, the macOS agent's, after mav2287/mac-guest-agent's table size, which internal/controllers/guestagent's MaxStrays (24
 * commands abandoned unfinished before timer polls are refused) was sized against. */
#define MAX_PROCS 64
#define CAPTURE_MAX (1024 * 1024)   /* per stream; excess is discarded and flagged */
#define STREAM_MAX (256 * 1024)     /* a session's unread output per stream: past it, none is read */
#define READ_MAX (48 * 1024)        /* guest-exec-read's default answer, 64 KiB as base64 */
#define INPUT_MAX (256 * 1024)      /* a session's unwritten stdin: past it, guest-exec-input refuses */
#define SESSION_ORPHAN 120          /* seconds without a read before a session is hung up */
#define SESSION_KILL 30             /* and seconds after that before it is killed, or forgotten */

extern char **environ;

typedef struct {
    int used;
    pid_t pid;
    int reaped;
    int lost;                       /* reaped, but not by the agent: no status */
    int status;
    int capture;
    int in_fd, out_fd, err_fd;      /* parent ends, -1 when closed */
    sbuf in;
    size_t in_off;
    sbuf out, err;
    int out_trunc, err_trunc;
    int stream;                     /* a session: output read as it comes, by guest-exec-read */
    int keep_stdin;                 /* stdin stays open for guest-exec-input until its "eof" */
    int in_eof;                     /* the host said eof: stdin ends once its buffer is written */
    int tty;                        /* out_fd is a pty's master, in_fd a dup of it */
    size_t out_off, err_off;        /* how much of out and err has been handed over */
    time_t touched;                 /* a session's last read, for SESSION_ORPHAN */
    int orphaned;                   /* 1 hung up, 2 killed */
} proc;

static proc procs[MAX_PROCS];

int qga_exec_strict = 0;   /* --strict-exec: upstream qemu-ga semantics, fail guest-exec itself */

static void close_fd(int *fd)
{
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

/* What of b has not been handed over yet: from off on. */
static size_t unread(const sbuf *b, size_t off)
{
    return b->len > off ? b->len - off : 0;
}

/* Moves what has been handed over out of b, once there is enough of it to be worth the copy. */
static void compact(sbuf *b, size_t *off)
{
    if (*off == 0 || (*off < 16384 && *off < b->len))
        return;
    memmove(b->p, b->p + *off, b->len - *off);
    b->len -= *off;
    *off = 0;
}

static void drain(int *fd, sbuf *b, int *trunc, int stream, size_t *off)
{
    char buf[4096];

    while (*fd >= 0) {
        ssize_t n;

        if (stream) {
            size_t room;

            compact(b, off);
            room = unread(b, *off) < STREAM_MAX ? STREAM_MAX - unread(b, *off) : 0;
            if (room == 0)
                return;             /* held back: the child waits for the host to read */
            n = read(*fd, buf, room < sizeof buf ? room : sizeof buf);
        } else {
            n = read(*fd, buf, sizeof buf);
        }
        if (n > 0) {
            size_t room = stream ? (size_t)n : b->len < CAPTURE_MAX ? CAPTURE_MAX - b->len : 0;
            size_t take = (size_t)n < room ? (size_t)n : room;

            if (take)
                sb_append(b, buf, take);
            if (take < (size_t)n)
                *trunc = 1;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        close_fd(fd);               /* EOF or error; a pty's master says EIO once its slave is gone */
    }
}

static void feed(proc *p)
{
    while (p->in_fd >= 0) {
        ssize_t n;

        if (p->in_off >= p->in.len) {
            sb_reset(&p->in);
            p->in_off = 0;
            if (p->keep_stdin && !p->in_eof)
                return;             /* more may come by guest-exec-input */
            if (p->tty && p->keep_stdin) {
                /* A terminal's end of input is its EOF character, not a closed descriptor: the
                 * master is the child's stdout too. */
                static const char eof = 4;

                while (write(p->in_fd, &eof, 1) < 0 && errno == EINTR)
                    ;
            }
            close_fd(&p->in_fd);
            return;
        }
        n = write(p->in_fd, p->in.p + p->in_off, p->in.len - p->in_off);
        if (n > 0) {
            p->in_off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        close_fd(&p->in_fd);        /* EPIPE: child closed its stdin */
    }
}

/* A session's child leads a process group of its own (a session, with "tty"): what it started
 * hears the signal too. A plain guest-exec's child does not. */
static void signal_proc(proc *p, int sig)
{
    if (p->stream && kill(-p->pid, sig) == 0)
        return;
    kill(p->pid, sig);
}

static void free_proc(proc *p)
{
    close_fd(&p->in_fd);
    close_fd(&p->out_fd);
    close_fd(&p->err_fd);
    sb_free(&p->in);
    sb_free(&p->out);
    sb_free(&p->err);
    p->used = 0;
}

static void service_proc(proc *p)
{
    feed(p);
    drain(&p->out_fd, &p->out, &p->out_trunc, p->stream, &p->out_off);
    drain(&p->err_fd, &p->err, &p->err_trunc, p->stream, &p->err_off);
    if (!p->reaped) {
        int st = 0;
        pid_t r = waitpid(p->pid, &st, WNOHANG);

        /* ECHILD: the child is gone and its status with it. The kernel reaps the children of a
         * process that ignores SIGCHLD, and a launcher can leave the agent so across exec. Without
         * this, guest-exec-status said "exited": false for as long as anyone asked: on 2026-09-27
         * and 2026-10-08 El Capitan's installer agent never said that a `diskutil list` it had run
         * had exited, and `ps -p` found no such process. main() puts SIGCHLD back at its default;
         * this is for whatever is left. */
        if (r < 0 && errno == ECHILD)
            p->lost = 1;
        if (r == p->pid || p->lost) {
            p->reaped = 1;
            p->status = st;
            /* Final drain: whatever the child wrote before exiting is in the pipes. A session
             * keeps its pipes for what is held back, until the host has read it; a pty's master
             * has nothing more to say once the last slave has gone, but may still hold that. */
            drain(&p->out_fd, &p->out, &p->out_trunc, p->stream, &p->out_off);
            drain(&p->err_fd, &p->err, &p->err_trunc, p->stream, &p->err_off);
            close_fd(&p->in_fd);
            if (!p->stream) {
                close_fd(&p->out_fd);
                close_fd(&p->err_fd);
            }
        }
    }
    if (!p->stream)
        return;
    {
        time_t idle = time(NULL) - p->touched;

        if (!p->reaped && p->orphaned == 0 && idle >= SESSION_ORPHAN) {
            qga_log("session %ld: not read for %d s, hanging up", (long)p->pid, SESSION_ORPHAN);
            p->orphaned = 1;
            signal_proc(p, SIGHUP);
        } else if (!p->reaped && p->orphaned == 1 && idle >= SESSION_ORPHAN + SESSION_KILL) {
            p->orphaned = 2;
            signal_proc(p, SIGKILL);
        } else if (p->reaped && idle >= SESSION_ORPHAN + SESSION_KILL) {
            qga_log("session %ld: exited and not read for %d s, forgotten", (long)p->pid,
                    SESSION_ORPHAN + SESSION_KILL);
            free_proc(p);
        }
    }
}

static void poll_fill(fd_set *r, fd_set *w, int *maxfd)
{
    int k;

    for (k = 0; k < MAX_PROCS; k++) {
        proc *p = &procs[k];

        if (!p->used || (p->reaped && !p->stream))
            continue;
        if (p->out_fd >= 0 && (!p->stream || unread(&p->out, p->out_off) < STREAM_MAX)) {
            FD_SET(p->out_fd, r);
            if (p->out_fd > *maxfd) *maxfd = p->out_fd;
        }
        if (p->err_fd >= 0 && (!p->stream || unread(&p->err, p->err_off) < STREAM_MAX)) {
            FD_SET(p->err_fd, r);
            if (p->err_fd > *maxfd) *maxfd = p->err_fd;
        }
        if (p->in_fd >= 0 && (p->in_off < p->in.len || !p->keep_stdin || p->in_eof)) {
            FD_SET(p->in_fd, w);
            if (p->in_fd > *maxfd) *maxfd = p->in_fd;
        }
    }
}

static void poll_service(void)
{
    int k;

    for (k = 0; k < MAX_PROCS; k++)
        if (procs[k].used && (!procs[k].reaped || procs[k].stream))
            service_proc(&procs[k]);
}

static const qga_poller poller = { poll_fill, poll_service };

static void set_nonblock_cloexec(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);

    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static char **string_array(const json *a)
{
    char **v = (char **)qga_xmalloc((a->n + 1) * sizeof *v);
    size_t k;

    for (k = 0; k < a->n; k++)
        v[k] = a->items[k]->s;
    v[a->n] = NULL;
    return v;
}

static int strings_only(const json *a)
{
    size_t k;

    for (k = 0; k < a->n; k++)
        if (a->items[k]->type != J_STR)
            return 0;
    return 1;
}

/* Opens a pseudo-terminal: its master, and the path of its slave in slave.
 *
 * On HP-UX these are the BSD pairs, /dev/ptym/ptyXY and /dev/pty/ttyXY (pqrs and 0-f: 64 of them
 * as installed). Its STREAMS /dev/ptmx is not used: on 11.31 under QEMU (2026-12-18) any ioctl on
 * a slave this agent opened from it -- tcgetattr, even I_FIND -- waited for ever, in the process
 * that opened the master as in a child, with and without ptem and ldterm pushed, while the BSD pair
 * answered at once. The other branches are the macOS agent's: Darwin's /dev/ptmx, Linux's for host
 * tests, and BSD pairs under /dev. */
static int open_pty(int *master, char *slave, size_t slavelen)
{
#if defined(__hpux)
    static const char l1[] = "pqrstuvwxyzabcde", l2[] = "0123456789abcdef";
    static const char mdir[] = "/dev/ptym/pty", sdir[] = "/dev/pty/tty";
#else
    static const char l1[] = "pqrstuvwxyzPQRST", l2[] = "0123456789abcdefghijklmnopqrstuv";
    static const char mdir[] = "/dev/pty", sdir[] = "/dev/tty";
#endif
    char path[32];
    int fd;
    size_t i, j;

#if defined(__hpux)
#elif defined(TIOCPTYGNAME) && defined(TIOCPTYGRANT) && defined(TIOCPTYUNLK)
    fd = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    if (fd >= 0) {
        char name[128];

        if (ioctl(fd, TIOCPTYGRANT) == 0 && ioctl(fd, TIOCPTYUNLK) == 0 &&
            ioctl(fd, TIOCPTYGNAME, name) == 0) {
            name[sizeof name - 1] = '\0';
            strncpy(slave, name, slavelen - 1);
            slave[slavelen - 1] = '\0';
            *master = fd;
            return 0;
        }
        close(fd);
    }
#elif defined(TIOCGPTN) && defined(TIOCSPTLCK)
    fd = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    if (fd >= 0) {
        unsigned int n = 0;
        int unlock = 0;

        if (ioctl(fd, TIOCSPTLCK, &unlock) == 0 && ioctl(fd, TIOCGPTN, &n) == 0) {
            sprintf(path, "/dev/pts/%u", n);
            strncpy(slave, path, slavelen - 1);
            slave[slavelen - 1] = '\0';
            *master = fd;
            return 0;
        }
        close(fd);
    }
#endif
    for (i = 0; l1[i]; i++) {
        for (j = 0; l2[j]; j++) {
            sprintf(path, "%s%c%c", mdir, l1[i], l2[j]);
            fd = open(path, O_RDWR | O_NOCTTY);
            if (fd < 0) {
                if (errno == ENOENT)
                    break;          /* no more pairs with this letter */
                continue;           /* in use */
            }
            sprintf(path, "%s%c%c", sdir, l1[i], l2[j]);
            if (access(path, R_OK | W_OK) == 0) {
                strncpy(slave, path, slavelen - 1);
                slave[slavelen - 1] = '\0';
                *master = fd;
                return 0;
            }
            close(fd);
        }
    }
    errno = EAGAIN;
    return -1;
}

#if defined(__hpux)
/* What a login terminal has. HP-UX hands out a pty with every flag off and its old control characters
 * (intr DEL, erase #, kill @): no echo, no lines, no ^C. sshd sets the client's modes on it; this sets
 * what stty sane and a VT100 would. */
static void sane_terminal(int fd)
{
    struct termios t;

    if (tcgetattr(fd, &t) != 0)
        return;
    t.c_iflag = BRKINT | ICRNL | IXON;
    t.c_oflag = OPOST | ONLCR;
    t.c_cflag = (t.c_cflag & ~(CSIZE | PARENB)) | CS8 | CREAD | HUPCL;
    t.c_lflag = ISIG | ICANON | IEXTEN | ECHO | ECHOE | ECHOK;
#ifdef ECHOCTL
    t.c_lflag |= ECHOCTL;
#endif
#ifdef ECHOKE
    t.c_lflag |= ECHOKE;
#endif
    t.c_cc[VINTR] = 3;              /* ^C */
    t.c_cc[VQUIT] = 0x1c;           /* ^\ */
    t.c_cc[VERASE] = 0x7f;          /* DEL, which a VT100's backspace key sends */
    t.c_cc[VKILL] = 0x15;           /* ^U */
    t.c_cc[VEOF] = 4;               /* ^D */
    t.c_cc[VSTART] = 0x11;          /* ^Q */
    t.c_cc[VSTOP] = 0x13;           /* ^S */
#ifdef VSUSP
    t.c_cc[VSUSP] = 0x1a;           /* ^Z */
#endif
#ifdef VWERASE
    t.c_cc[VWERASE] = 0x17;         /* ^W */
#endif
#ifdef VLNEXT
    t.c_cc[VLNEXT] = 0x16;          /* ^V */
#endif
    cfsetispeed(&t, B38400);
    cfsetospeed(&t, B38400);
    tcsetattr(fd, TCSANOW, &t);
}
#endif

/* setenv(3) for a libc that may not have it: putenv, with a string that is never freed (the child
 * execs right after). */
static void set_env(const char *name, const char *value)
{
    char *e = (char *)qga_xmalloc(strlen(name) + strlen(value) + 2);

    sprintf(e, "%s=%s", name, value);
    putenv(e);
}

/* A terminal session's environment, where the host gave none: the agent's own, which the rc script
 * left bare, with what a login would have set, and the account's home to start in. */
static void session_env(void)
{
    struct passwd *pw = getpwuid(getuid());

    if (pw) {
        if (!getenv("HOME") && pw->pw_dir)
            set_env("HOME", pw->pw_dir);
        if (!getenv("USER"))
            set_env("USER", pw->pw_name);
        if (!getenv("LOGNAME"))
            set_env("LOGNAME", pw->pw_name);
        if (!getenv("SHELL") && pw->pw_shell && pw->pw_shell[0])
            set_env("SHELL", pw->pw_shell);
        if (pw->pw_dir)
            chdir(pw->pw_dir);
    }
    if (!getenv("PATH"))
        set_env("PATH", "/usr/bin:/usr/sbin:/sbin:/usr/local/bin");
    if (!getenv("TERM"))
        set_env("TERM", "vt100");
}

static int cmd_exec(const json *args, json **ret, char *err, size_t errlen)
{
    const char *path = NULL, *input = NULL;
    const json *jarg = json_obj_get(args, "arg");
    const json *jenv = json_obj_get(args, "env");
    int capture = 0, stream = 0, keep_stdin = 0, tty = 0, k, master = -1;
    int in_p[2], out_p[2], err_p[2], st_p[2];
    qga_i64 rows = 0, cols = 0;
    char **argv, **envp = NULL, *script = NULL, ebuf[16], slave[128];
    proc *p;
    pid_t pid;
    ssize_t n;

    if (qga_need_str(args, "path", &path, err, errlen) ||
        qga_opt_str(args, "input-data", &input, err, errlen) ||
        qga_opt_bool(args, "capture-output", &capture, err, errlen) ||
        qga_opt_bool(args, "stream", &stream, err, errlen) ||
        qga_opt_bool(args, "stdin", &keep_stdin, err, errlen) ||
        qga_opt_bool(args, "tty", &tty, err, errlen) ||
        qga_opt_int(args, "rows", &rows, err, errlen) ||
        qga_opt_int(args, "cols", &cols, err, errlen))
        return 1;
    if (jarg && (jarg->type != J_ARR || !strings_only(jarg)))
        return qga_seterr(err, errlen, "Invalid parameter type for 'arg', expected: array of string");
    if (jenv && (jenv->type != J_ARR || !strings_only(jenv)))
        return qga_seterr(err, errlen, "Invalid parameter type for 'env', expected: array of string");
    if (rows < 0 || rows > 65535 || cols < 0 || cols > 65535)
        return qga_seterr(err, errlen, "rows and cols must be between 0 and 65535");
    if (tty || keep_stdin)
        stream = 1;                 /* a session is read as it runs */
    if (stream)
        capture = 1;

    for (k = 0; k < MAX_PROCS && procs[k].used; k++)
        ;
    if (k == MAX_PROCS)
        return qga_seterr(err, errlen, "too many unreaped guest-exec processes");
    p = &procs[k];
    memset(p, 0, sizeof *p);
    p->in_fd = p->out_fd = p->err_fd = -1;
    sb_init(&p->in);
    sb_init(&p->out);
    sb_init(&p->err);
    if (input && base64_decode(input, strlen(input), &p->in) != 0) {
        sb_free(&p->in);
        return qga_seterr(err, errlen, "invalid base64 in 'input-data'");
    }
    if (tty && open_pty(&master, slave, sizeof slave) != 0) {
        sb_free(&p->in);
        return qga_seterr(err, errlen, "no pseudo-terminal: %s", strerror(errno));
    }

    /* argv[0] is path; the protocol's "arg" list supplies argv[1..]. A missing /usr/bin/stat (HP-UX
     * has none) is replaced by this binary's own stat applet. The netstat stand-in of the macOS
     * agent is never chosen here (qga_netstat_native() is 0, commands/netstat.c). */
    {
        size_t na = jarg ? jarg->n : 0, i, front = 1;
        const char *applet = NULL;
        int cheap_netstat = qga_netstat_native() && qga_self_path[0] && access(qga_self_path, X_OK) == 0;

        if (strcmp(path, "/usr/bin/stat") == 0 && access(path, X_OK) != 0 && qga_self_path[0])
            applet = "stat";
        else if (cheap_netstat && strcmp(path, "/usr/sbin/netstat") == 0 && na == 3) {
            char *a[3];

            for (i = 0; i < 3; i++)
                a[i] = jarg->items[i]->s;
            if (qga_netstat_args_match(3, a))
                applet = "netstat";
        } else if (cheap_netstat && strcmp(path, "/bin/sh") == 0 && na == 2 &&
                   strcmp(jarg->items[0]->s, "-c") == 0)
            script = qga_netstat_rewrite(jarg->items[1]->s, qga_self_path);
        if (applet) {
            front = 3;
            path = qga_self_path;
        }
        argv = (char **)qga_xmalloc((na + front + 1) * sizeof *argv);
        argv[0] = (char *)path;
        if (applet) {
            argv[1] = "--applet";
            argv[2] = (char *)applet;
        }
        for (i = 0; i < na; i++)
            argv[i + front] = jarg->items[i]->s;
        if (script)
            argv[na + front - 1] = script;
        argv[na + front] = NULL;
    }
    if (jenv)
        envp = string_array(jenv);

    in_p[0] = in_p[1] = out_p[0] = out_p[1] = err_p[0] = err_p[1] = -1;
    if ((!tty && (pipe(in_p) < 0 || pipe(out_p) < 0 || pipe(err_p) < 0)) || pipe(st_p) < 0) {
        int e = errno;

        for (k = 0; k < 2; k++) {
            if (in_p[k] >= 0) close(in_p[k]);
            if (out_p[k] >= 0) close(out_p[k]);
            if (err_p[k] >= 0) close(err_p[k]);
        }
        if (master >= 0)
            close(master);
        free(argv);
        free(envp);
        free(script);
        sb_free(&p->in);
        return qga_seterr(err, errlen, "pipe failed: %s", strerror(e));
    }
    fcntl(st_p[1], F_SETFD, FD_CLOEXEC);    /* closes on exec: parent sees EOF = success */

    pid = fork();
    if (pid < 0) {
        int e = errno;
        for (k = 0; k < 2; k++) {
            if (in_p[k] >= 0) close(in_p[k]);
            if (out_p[k] >= 0) close(out_p[k]);
            if (err_p[k] >= 0) close(err_p[k]);
            close(st_p[k]);
        }
        if (master >= 0)
            close(master);
        free(argv);
        free(envp);
        free(script);
        sb_free(&p->in);
        return qga_seterr(err, errlen, "fork failed: %s", strerror(e));
    }
    if (pid == 0) {
        qga_default_signals();      /* what the agent ignores or blocks is not the command's */
        if (tty) {
            int s;

            setsid();               /* a session of its own, for the terminal to be its own */
            s = open(slave, O_RDWR);
            if (s < 0) {
                sprintf(ebuf, "%d", errno);
                write(st_p[1], ebuf, strlen(ebuf));
                _exit(127);
            }
#ifdef TIOCSCTTY
            ioctl(s, TIOCSCTTY, 0);
#endif
#if defined(__hpux)
            sane_terminal(s);
#endif
            if (rows > 0 && cols > 0) {
                /* On the slave, once open: Darwin's first open of a slave resets the size the
                 * master was given before it (live, macOS 15: "0 0"). */
                struct winsize ws;

                memset(&ws, 0, sizeof ws);
                ws.ws_row = (unsigned short)rows;
                ws.ws_col = (unsigned short)cols;
                ioctl(s, TIOCSWINSZ, &ws);
            }
            dup2(s, 0);
            dup2(s, 1);
            dup2(s, 2);
        } else {
            int devnull = open("/dev/null", O_RDWR);

            if (stream)
                setpgid(0, 0);      /* a signal from the host reaches what it starts too */
            dup2(in_p[0], 0);
            dup2(capture ? out_p[1] : devnull, 1);
            dup2(capture ? err_p[1] : devnull, 2);
        }
        for (k = 3; k < 256; k++)
            if (k != st_p[1])
                close(k);
        if (envp)
            environ = envp;
        else if (tty)
            session_env();
        execvp(path, argv);
        sprintf(ebuf, "%d", errno);
        write(st_p[1], ebuf, strlen(ebuf));
        _exit(127);
    }

    if (!tty) {
        close(in_p[0]);
        close(out_p[1]);
        close(err_p[1]);
    }
    close(st_p[1]);
    free(argv);
    free(envp);
    free(script);

    /* The child reports exec failure through st_p; EOF means exec succeeded. */
    n = read(st_p[0], ebuf, sizeof ebuf - 1);
    close(st_p[0]);
    if (n > 0) {
        ebuf[n] = '\0';
        if (qga_exec_strict) {
            int status;

            waitpid(pid, &status, 0);
            if (tty) {
                close(master);
            } else {
                close(in_p[1]);
                close(out_p[0]);
                close(err_p[0]);
            }
            sb_free(&p->in);
            return qga_seterr(err, errlen, "Failed to execute child process \"%s\" (%s)",
                              path, strerror(atoi(ebuf)));
        }
        /* Default, matching the Perl agent the host tooling was written against: the
         * request succeeds, the child exits 127 and its stderr says why. */
        if (capture) {
            char msg[512];

            sprintf(msg, "exec %.300s: %s\n", path, strerror(atoi(ebuf)));
            sb_puts(tty ? &p->out : &p->err, msg);
        }
    }

    p->used = 1;
    p->pid = pid;
    p->capture = capture;
    p->stream = stream;
    p->keep_stdin = keep_stdin;
    p->tty = tty;
    p->touched = time(NULL);
    if (tty) {
        p->out_fd = master;
        p->in_fd = keep_stdin || p->in.len > 0 ? dup(master) : -1;
        set_nonblock_cloexec(p->out_fd);
        if (p->in_fd >= 0)
            set_nonblock_cloexec(p->in_fd);
    } else {
        p->in_fd = in_p[1];
        p->out_fd = out_p[0];
        p->err_fd = err_p[0];
        set_nonblock_cloexec(p->in_fd);
        set_nonblock_cloexec(p->out_fd);
        set_nonblock_cloexec(p->err_fd);
    }
    service_proc(p);                /* start feeding stdin right away */

    {
        json *o = json_obj();
        json_obj_set(o, "pid", json_int(pid));
        *ret = o;
    }
    return 0;
}

static proc *find_proc(qga_i64 pid)
{
    int k;

    for (k = 0; k < MAX_PROCS; k++)
        if (procs[k].used && procs[k].pid == pid)
            return &procs[k];
    return NULL;
}

/* Sets key to the base64 of what of b has not been handed over, up to max bytes, and hands it over. */
static size_t hand_over(json *o, const char *key, sbuf *b, size_t *off, size_t max)
{
    size_t n = unread(b, *off);
    sbuf enc;

    if (n > max)
        n = max;
    sb_init(&enc);
    base64_encode((const unsigned char *)(b->p ? b->p + *off : ""), n, &enc);
    json_obj_set(o, key, json_strn(sb_cstr(&enc), enc.len));
    sb_free(&enc);
    *off += n;
    return n;
}

static int lost_error(proc *p, char *err, size_t errlen)
{
    long pid = (long)p->pid;

    free_proc(p);
    return qga_seterr(err, errlen, "PID %ld exited, but its exit status was lost", pid);
}

static void put_exit(json *o, const proc *p)
{
    if (WIFEXITED(p->status))
        json_obj_set(o, "exitcode", json_int(WEXITSTATUS(p->status)));
    else if (WIFSIGNALED(p->status))
        json_obj_set(o, "signal", json_int(WTERMSIG(p->status)));
}

static int cmd_exec_status(const json *args, json **ret, char *err, size_t errlen)
{
    qga_i64 pid = 0;
    json *o;
    proc *p;

    if (qga_need_int(args, "pid", &pid, err, errlen))
        return 1;
    p = find_proc(pid);
    if (!p)
        return qga_seterr(err, errlen, "PID %lld does not exist", pid);

    service_proc(p);
    if (p->lost)
        return lost_error(p, err, errlen);
    o = json_obj();
    json_obj_set(o, "exited", json_bool(p->reaped));
    if (p->reaped) {
        put_exit(o, p);
        if (p->capture) {
            hand_over(o, "out-data", &p->out, &p->out_off, (size_t)-1);
            hand_over(o, "err-data", &p->err, &p->err_off, (size_t)-1);
            json_obj_set(o, "out-truncated", json_bool(p->out_trunc));
            json_obj_set(o, "err-truncated", json_bool(p->err_trunc));
        }
        free_proc(p);               /* result delivered: like upstream qemu-ga, the pid is forgotten */
    }
    *ret = o;
    return 0;
}

static proc *session(const json *args, char *err, size_t errlen)
{
    qga_i64 pid = 0;
    proc *p;

    if (qga_need_int(args, "pid", &pid, err, errlen))
        return NULL;
    p = find_proc(pid);
    if (!p) {
        qga_seterr(err, errlen, "PID %lld does not exist", pid);
        return NULL;
    }
    if (!p->stream) {
        qga_seterr(err, errlen, "PID %lld is not a session: guest-exec it with \"stream\"", pid);
        return NULL;
    }
    p->touched = time(NULL);
    return p;
}

/* guest-exec-read: what the command wrote since the last read, out-data and err-data together at
 * most max-bytes; "exited" only once it has exited and everything it wrote has been read, with its
 * exitcode or signal, after which the pid is forgotten. A pipe still held open by something the
 * command started does not keep it from having exited: what is in it then is read, and the rest is
 * not waited for. A command whose exit status was lost is an error once its output has been read. stdin-pending is what guest-exec-input was given and the command has not read. */
static int cmd_exec_read(const json *args, json **ret, char *err, size_t errlen)
{
    qga_i64 max = READ_MAX;
    size_t got;
    json *o;
    proc *p = session(args, err, errlen);

    if (!p || qga_opt_int(args, "max-bytes", &max, err, errlen))
        return 1;
    if (max <= 0 || max > CAPTURE_MAX)
        return qga_seterr(err, errlen, "max-bytes must be between 1 and %d", CAPTURE_MAX);
    service_proc(p);
    if (p->lost && unread(&p->out, p->out_off) == 0 && unread(&p->err, p->err_off) == 0)
        return lost_error(p, err, errlen);
    o = json_obj();
    got = hand_over(o, "out-data", &p->out, &p->out_off, (size_t)max);
    hand_over(o, "err-data", &p->err, &p->err_off, (size_t)max - got);
    json_obj_set(o, "stdin-pending", json_int((qga_i64)(p->in.len - p->in_off)));
    if (p->reaped && !p->lost && unread(&p->out, p->out_off) == 0 && unread(&p->err, p->err_off) == 0) {
        json_obj_set(o, "exited", json_bool(1));
        put_exit(o, p);
        free_proc(p);
    } else {
        json_obj_set(o, "exited", json_bool(0));
    }
    *ret = o;
    return 0;
}

/* guest-exec-input: input-data for the command's stdin, and with eof the end of it. "closed" says
 * the command has closed its stdin, and what it was given is dropped. */
static int cmd_exec_input(const json *args, json **ret, char *err, size_t errlen)
{
    const char *input = NULL;
    int eof = 0;
    json *o;
    proc *p = session(args, err, errlen);

    if (!p || qga_opt_str(args, "input-data", &input, err, errlen) ||
        qga_opt_bool(args, "eof", &eof, err, errlen))
        return 1;
    if (!p->keep_stdin)
        return qga_seterr(err, errlen, "PID %ld was not started with \"stdin\"", (long)p->pid);
    o = json_obj();
    if (p->in_fd < 0 || p->in_eof) {
        json_obj_set(o, "closed", json_bool(1));
        json_obj_set(o, "stdin-pending", json_int(0));
        *ret = o;
        return 0;
    }
    if (input) {
        sbuf dec;

        sb_init(&dec);
        if (base64_decode(input, strlen(input), &dec) != 0) {
            sb_free(&dec);
            json_free(o);
            return qga_seterr(err, errlen, "invalid base64 in 'input-data'");
        }
        if (p->in.len - p->in_off + dec.len > INPUT_MAX) {
            sb_free(&dec);
            json_free(o);
            return qga_seterr(err, errlen, "stdin is %lu bytes behind; send less, later",
                              (unsigned long)(p->in.len - p->in_off));
        }
        compact(&p->in, &p->in_off);
        if (dec.len)
            sb_append(&p->in, dec.p, dec.len);
        sb_free(&dec);
    }
    if (eof)
        p->in_eof = 1;
    feed(p);
    json_obj_set(o, "closed", json_bool(p->in_fd < 0 && !p->in_eof));
    json_obj_set(o, "stdin-pending", json_int((qga_i64)(p->in.len - p->in_off)));
    *ret = o;
    return 0;
}

/* guest-exec-resize: the terminal's size, which the kernel tells the command with SIGWINCH. */
static int cmd_exec_resize(const json *args, json **ret, char *err, size_t errlen)
{
    qga_i64 rows = 0, cols = 0;
    struct winsize ws;
    proc *p = session(args, err, errlen);

    if (!p || qga_need_int(args, "rows", &rows, err, errlen) ||
        qga_need_int(args, "cols", &cols, err, errlen))
        return 1;
    if (!p->tty)
        return qga_seterr(err, errlen, "PID %ld has no terminal", (long)p->pid);
    if (rows <= 0 || rows > 65535 || cols <= 0 || cols > 65535)
        return qga_seterr(err, errlen, "rows and cols must be between 1 and 65535");
    if (p->out_fd < 0) {
        *ret = NULL;                /* the terminal is gone with the command */
        return 0;
    }
    memset(&ws, 0, sizeof ws);
    ws.ws_row = (unsigned short)rows;
    ws.ws_col = (unsigned short)cols;
    if (ioctl(p->out_fd, TIOCSWINSZ, &ws) < 0)
        return qga_seterr(err, errlen, "resizing the terminal: %s", strerror(errno));
    *ret = NULL;
    return 0;
}

/* guest-exec-signal: a signal to the command's process group. */
static int cmd_exec_signal(const json *args, json **ret, char *err, size_t errlen)
{
    qga_i64 sig = 0;
    proc *p = session(args, err, errlen);

    if (!p || qga_need_int(args, "signal", &sig, err, errlen))
        return 1;
    if (sig <= 0 || sig >= 32)
        return qga_seterr(err, errlen, "signal %lld is not one", sig);
    if (!p->reaped)
        signal_proc(p, (int)sig);
    *ret = NULL;
    return 0;
}

void qga_exec_register(void)
{
    qga_register_ex("guest-exec", cmd_exec, QGA_BLOCK_FROZEN);
    qga_register("guest-exec-status", cmd_exec_status);
    qga_register("guest-exec-read", cmd_exec_read);
    qga_register_ex("guest-exec-input", cmd_exec_input, QGA_BLOCK_FROZEN);
    qga_register("guest-exec-resize", cmd_exec_resize);
    qga_register("guest-exec-signal", cmd_exec_signal);
    qga_add_poller(&poller);
}
