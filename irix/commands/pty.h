/* pty.h - a pseudo-terminal for a session (commands/exec.c): the one part of the sessions that is
 * the system's own. */
#ifndef QGA_PTY_H
#define QGA_PTY_H

#include <stddef.h>

/* Opens a pseudo-terminal: its master in *master, close-on-exec, and the path of its slave in slave.
 * 0, or -1 with errno set. */
int qga_open_pty(int *master, char *slave, size_t slavelen);

/* Sets the slave fd's modes to what a host's terminal emulator sends and expects. 0, or -1. */
int qga_pty_modes(int fd);

#endif
