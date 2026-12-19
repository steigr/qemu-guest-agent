/* pty.c - a pseudo-terminal for a session (commands/exec.c).
 *
 * IRIX: _getpty(3C), which clones /dev/ptc and names the slave /dev/ttyqN. Its last argument says
 * not to fork mkpts, the setuid helper that gives the slave to the caller: the agent is root, and a
 * child of its own would be one more process for its SIGCHLD to reap. The slave is left to the
 * child to open after setsid(), which makes it its controlling terminal, System V's way.
 *
 * Elsewhere, for the host tests (tests/agent) only: /dev/ptmx with Linux's or Darwin's ioctls.
 *
 * A new IRIX pty has System V's modes: intr is DEL, susp is off, istrip clears every byte's eighth
 * bit and tab3 expands tabs (live, 6.5.22 under IRIS: stty -a in a session). A host's terminal
 * sends ^C, ^Z and DEL for backspace, and UTF-8, so qga_pty_modes sets those, as BSD and Linux
 * have them from the start. */
#include "../core/util.h"
#include "pty.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

static int found(int fd, const char *name, int *master, char *slave, size_t slavelen)
{
    if (strlen(name) >= slavelen) {
        close(fd);
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(slave, name);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    *master = fd;
    return 0;
}

int qga_pty_modes(int fd)
{
    struct termios t;

    if (tcgetattr(fd, &t) != 0)
        return -1;
    t.c_cc[VINTR] = 0x03;           /* ^C */
    t.c_cc[VQUIT] = 0x1c;           /* ^\ */
    t.c_cc[VERASE] = 0x7f;          /* DEL */
    t.c_cc[VKILL] = 0x15;           /* ^U */
    t.c_cc[VEOF] = 0x04;            /* ^D */
#ifdef VSUSP
    t.c_cc[VSUSP] = 0x1a;           /* ^Z */
#endif
    t.c_iflag &= ~(tcflag_t)ISTRIP;
    t.c_cflag = (t.c_cflag & ~(tcflag_t)CSIZE) | CS8;
#ifdef TABDLY
    t.c_oflag = (t.c_oflag & ~(tcflag_t)TABDLY) | TAB0;
#endif
    return tcsetattr(fd, TCSANOW, &t);
}

int qga_open_pty(int *master, char *slave, size_t slavelen)
{
    int fd;

#if defined(__sgi)
    char *name = _getpty(&fd, O_RDWR | O_NOCTTY, 0620, 1);

    if (!name) {
        if (errno == 0)
            errno = EAGAIN;
        return -1;
    }
    return found(fd, name, master, slave, slavelen);
#elif defined(TIOCPTYGNAME) && defined(TIOCPTYGRANT) && defined(TIOCPTYUNLK)
    char name[128];

    fd = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    if (fd < 0)
        return -1;
    if (ioctl(fd, TIOCPTYGRANT) != 0 || ioctl(fd, TIOCPTYUNLK) != 0 ||
        ioctl(fd, TIOCPTYGNAME, name) != 0) {
        int e = errno;

        close(fd);
        errno = e;
        return -1;
    }
    name[sizeof name - 1] = '\0';
    return found(fd, name, master, slave, slavelen);
#elif defined(TIOCGPTN) && defined(TIOCSPTLCK)
    char name[32];
    unsigned int n = 0;
    int unlock = 0;

    fd = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    if (fd < 0)
        return -1;
    if (ioctl(fd, TIOCSPTLCK, &unlock) != 0 || ioctl(fd, TIOCGPTN, &n) != 0) {
        int e = errno;

        close(fd);
        errno = e;
        return -1;
    }
    sprintf(name, "/dev/pts/%u", n);
    return found(fd, name, master, slave, slavelen);
#else
    (void)fd;
    (void)master;
    (void)slave;
    (void)slavelen;
    errno = ENOSYS;
    return -1;
#endif
}
