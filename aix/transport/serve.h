/* serve.h - the agent's serve loop. */
#ifndef QGA_SERVE_H
#define QGA_SERVE_H

typedef struct {
    /* the agent's serial node (QGA_TTY_DEFAULT, /dev/vty1), or "-" for stdin/stdout */
    const char *tty;
} qga_serve_cfg;

/* Serves until stdin ends (tty "-"); otherwise for ever, reopening the port when it is lost. */
int qga_serve(const qga_serve_cfg *cfg);

#endif
