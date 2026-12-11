/* frames.h: a surface-frames v1 producer on a listening unix socket.
 *
 * One sealed memfd region holds two frame slots.  A frame is copied into
 * the slot the peer is not reading, then painted once the previous paint
 * is acknowledged: at most one paint is in flight and a slot is never
 * written while the peer may read it.  Nothing here blocks on the peer:
 * frames presented meanwhile replace the staged one, and a frame equal to
 * the last one presented is not painted again.
 *
 * Frames are painted at their own fixed size, in one region mapped once:
 * Romacs scales the surface to its pane. */
#ifndef ROMACS_DOOM_FRAMES_H
#define ROMACS_DOOM_FRAMES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/un.h>

#include "channel.h"

#define FRAMES_PRODUCER 1
#define FRAMES_SLOTS 2
#define FRAMES_OPAQUE 0xff000000u

enum frames_state {
    FRAMES_LISTENING,  /* waiting for Romacs to connect */
    FRAMES_HANDSHAKE,  /* our hello sent, waiting for the peer's */
    FRAMES_READY,      /* region mapped: paints may go */
    FRAMES_CLOSED,     /* the peer left or broke the protocol */
};

/* A sealed shared memory region, by the id the peer knows it as. */
struct region {
    uint64_t id;
    int fd;
    uint8_t *map;
    size_t size;
};

struct frames {
    enum frames_state state;
    int listen_fd;
    int conn_fd;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    bool path_bound;     /* PATH is our socket: dev and ino say which */
    dev_t path_dev;
    ino_t path_ino;

    uint32_t width, height;
    struct region region;
    size_t slot_size;
    uint32_t *last;         /* the last frame presented */
    bool have_last;

    uint64_t record_seq;     /* our next record's seq; the hello is 0 */
    uint64_t paint_seq;      /* the last SHM_PAINT seq sent */
    bool in_flight;          /* a paint is not yet acknowledged */
    bool staged;             /* a frame waits in the free slot */
    int free_slot;           /* the slot a new frame is written to */

    struct decoder decoder;
};

/* Listen on PATH (mode 0600) and make the region for WIDTH x HEIGHT
 * frames.  Anything already at PATH is refused and left alone.
 * 0, or -1 with a message on stderr. */
int frames_open(struct frames *frames, const char *path, uint32_t width, uint32_t height);

/* The descriptor to poll for input, or -1 once closed. */
int frames_poll_fd(const struct frames *frames);

/* Handle POLLIN on frames_poll_fd: accept, read the peer's hello or
 * ACKs.  0, or -1 once the connection is over. */
int frames_on_readable(struct frames *frames);

/* Copy PIXELS (WIDTH x HEIGHT 0x00RRGGBB little-endian words) into the
 * free slot as opaque BGRA8 and paint it as soon as the peer allows; a
 * frame equal to the last one presented is dropped. */
void frames_present(struct frames *frames, const uint32_t *pixels);

/* Unmap the region for the peer, close everything, unlink the socket. */
void frames_close(struct frames *frames);

#endif
