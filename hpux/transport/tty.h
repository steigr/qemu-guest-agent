/* tty.h - channel open/discovery (the serve loop is serve.c). */
#ifndef QGA_TTY_H
#define QGA_TTY_H

#include <stddef.h>

#define QGA_AGENT_TTY "/dev/tty0p1"     /* the Diva card's second serial port */

typedef struct {
    int rfd;
    int wfd;
} channel;

/* Opens PATH non-blocking; a tty is also made raw (8N1, CLOCAL, no echo/flow control, 115200). PATH
 * "-" uses stdin/stdout, for testing without a port. Returns 0/-1. */
int tty_open(const char *path, channel *ch);
void tty_close(channel *ch);

/* The agent's port, QGA_AGENT_TTY; there is no log stream's. Returns 0 and fills out, -1 if there is
 * none. */
int tty_discover(int log, char *out, size_t outlen);

#endif
