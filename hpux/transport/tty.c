#include "tty.h"

#include "../core/dispatch.h"
#include "../core/util.h"

#include <sys/types.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

int tty_open(const char *path, channel *ch)
{
    struct termios t;
    int fd, fl;

    if (strcmp(path, "-") == 0) {
        ch->rfd = 0;
        ch->wfd = 1;
        return 0;
    }
    fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0)
        return -1;
    /* Raw, 8N1, no flow control, and the fastest speed asio0 takes. HP-UX puts a port back at 300
     * baud on its last close. The speed matters although QEMU's UART does not send at it: the
     * receive FIFO's timeout, after which the last bytes short of its trigger level are handed to
     * the guest, is four characters' time at it (133 ms a line at 300 baud). VMIN 1, so that an
     * empty port reads as EAGAIN and is waited for in select(), never polled: what HP-UX has not
     * been read in time it drops (a few bytes of a 4000-byte line now and then, in raw mode at
     * 115200 with a reader waiting). */
    if (tcgetattr(fd, &t) == 0) {
        t.c_iflag = 0;
        t.c_oflag = 0;
        t.c_lflag = 0;
        t.c_cflag = CS8 | CREAD | CLOCAL;
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
#if defined(B115200)
        cfsetispeed(&t, B115200);
        cfsetospeed(&t, B115200);
#elif defined(B38400)
        cfsetispeed(&t, B38400);
        cfsetospeed(&t, B38400);
#endif
        tcsetattr(fd, TCSANOW, &t);
        /* What a previous open left unsent is a reply to a host that has given up on it. Output
         * only: the input may already hold the host's resync. */
        tcflush(fd, TCOFLUSH);
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);     /* spawned children must not inherit the channel */
    fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    ch->rfd = ch->wfd = fd;
    return 0;
}

void tty_close(channel *ch)
{
    if (ch->rfd > 2)
        close(ch->rfd);
    ch->rfd = ch->wfd = -1;
}

int tty_discover(int log, char *out, size_t outlen)
{
    /* The Diva card's second port; its first is the console. No log stream port is wired by default:
     * dompteur's A400 has the agent's alone. */
    if (log || strlen(QGA_AGENT_TTY) >= outlen || access(QGA_AGENT_TTY, F_OK) != 0)
        return -1;
    strcpy(out, QGA_AGENT_TTY);
    return 0;
}
