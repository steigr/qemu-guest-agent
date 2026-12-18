/* tty.h - the serial channel (the serve loop is serve.c). */
#ifndef QGA_TTY_H
#define QGA_TTY_H

#include <stddef.h>

/* The agent's port on a pseries: the second virtual terminal (spapr-vty), AIX's /dev/vty1. AIX has
 * a driver for that and none for virtio. */
#define QGA_TTY_DEFAULT "/dev/vty1"

typedef struct {
    int rfd;
    int wfd;
} channel;

/* Opens PATH raw (8 bits, CLOCAL, no echo or flow control, non-blocking). PATH "-" uses
 * stdin/stdout, for testing without a serial device. Returns 0/-1. */
int tty_open(const char *path, channel *ch);
void tty_close(channel *ch);

#endif
