/* session.h: one run of the program, between Romacs and a frame source.
 *
 * Owns the frame socket, the key and mouse state and the control channel.  The
 * frame source (Doom or the test pattern) calls session_pump whenever it
 * may wait, and session_present for each frame.  The session ends the
 * process, cleanly, when stdin ends, the frame socket closes, a quit
 * arrives or a terminating signal does. */
#ifndef ROMACS_DOOM_SESSION_H
#define ROMACS_DOOM_SESSION_H

#include <stdint.h>

#include "frames.h"
#include "input.h"

struct session {
    struct frames frames;
    struct input input;
    void (*quit)(void); /* how the frame source exits; never returns */
};

extern struct session session;

/* Set up signals, the private control stdout, the frame socket on PATH,
 * and announce readiness.  Exits on failure. */
void session_start(const char *path, uint32_t width, uint32_t height);

/* Handle control input and frame socket traffic, waiting up to TIMEOUT_MS
 * (0: do not wait).  Calls session.quit when the session is over. */
void session_pump(int timeout_ms);

void session_present(const uint32_t *pixels);

/* Milliseconds on a monotonic clock. */
uint32_t session_ticks_ms(void);

#endif
