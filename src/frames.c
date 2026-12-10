/* frames.c: a surface-frames v1 producer on a listening unix socket. */
#define _GNU_SOURCE
#include "frames.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int send_record(struct frames *frames, uint16_t class_id, uint16_t kind,
                       const uint8_t *payload, uint32_t len, int fd)
{
    if (channel_send_record(frames->conn_fd, frames->record_seq, class_id, kind, payload, len,
                            fd) < 0) {
        fprintf(stderr, "romacs-game-doom: frame socket send: %s\n", strerror(errno));
        frames->state = FRAMES_CLOSED;
        return -1;
    }
    frames->record_seq++;
    return 0;
}

static int make_region(struct frames *frames)
{
    size_t size = frames->slot_size * FRAMES_SLOTS;
    frames->memfd = memfd_create("romacs-doom-fb", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (frames->memfd < 0)
        return -1;
    if (ftruncate(frames->memfd, (off_t)size) < 0)
        return -1;
    /* romacs-record's reader refuses a region that could be resized under
     * its mapping. */
    if (fcntl(frames->memfd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) < 0)
        return -1;
    void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, frames->memfd, 0);
    if (map == MAP_FAILED)
        return -1;
    frames->region = map;
    return 0;
}

/* Whether a listener answers on the socket at ADDR.  A socket file whose
 * listener died refuses connections: that one is stale. */
static bool socket_is_live(const struct sockaddr_un *addr)
{
    int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (probe < 0)
        return true; /* cannot tell: leave it alone */
    int connected = connect(probe, (const struct sockaddr *)addr, sizeof *addr);
    bool live = connected == 0 || errno != ECONNREFUSED;
    close(probe);
    return live;
}

static int bind_private(int fd, const struct sockaddr_un *addr)
{
    mode_t old = umask(0177);
    int bound = bind(fd, (const struct sockaddr *)addr, sizeof *addr);
    umask(old);
    return bound;
}

static int make_listener(struct frames *frames, const char *path)
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof addr.sun_path) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(addr.sun_path, path);
    strcpy(frames->path, path);
    frames->listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (frames->listen_fd < 0)
        return -1;
    struct stat st;
    if (bind_private(frames->listen_fd, &addr) < 0) {
        if (errno != EADDRINUSE)
            return -1;
        if (lstat(path, &st) < 0 || !S_ISSOCK(st.st_mode) || socket_is_live(&addr)) {
            errno = EADDRINUSE;
            return -1;
        }
        unlink(path);
        if (bind_private(frames->listen_fd, &addr) < 0)
            return -1;
    }
    if (stat(path, &st) < 0)
        return -1;
    frames->path_bound = true;
    frames->path_dev = st.st_dev;
    frames->path_ino = st.st_ino;
    if (chmod(path, 0600) < 0 || listen(frames->listen_fd, 1) < 0)
        return -1;
    return 0;
}

int frames_open(struct frames *frames, const char *path, uint32_t width, uint32_t height)
{
    memset(frames, 0, sizeof *frames);
    frames->listen_fd = frames->conn_fd = frames->memfd = -1;
    frames->width = width;
    frames->height = height;
    frames->slot_size = (size_t)width * height * 4;
    decoder_init(&frames->decoder);
    if (make_region(frames) < 0) {
        fprintf(stderr, "romacs-game-doom: frame region: %s\n", strerror(errno));
        frames_close(frames);
        return -1;
    }
    if (make_listener(frames, path) < 0) {
        fprintf(stderr, "romacs-game-doom: frame socket %s: %s\n", path, strerror(errno));
        frames_close(frames);
        return -1;
    }
    frames->state = FRAMES_LISTENING;
    return 0;
}

int frames_poll_fd(const struct frames *frames)
{
    switch (frames->state) {
    case FRAMES_LISTENING:
        return frames->listen_fd;
    case FRAMES_HANDSHAKE:
    case FRAMES_READY:
        return frames->conn_fd;
    default:
        return -1;
    }
}

/* Remove our socket from PATH, unless something else took its place. */
static void unlink_path(struct frames *frames)
{
    struct stat st;
    if (frames->path_bound && lstat(frames->path, &st) == 0 && st.st_dev == frames->path_dev
        && st.st_ino == frames->path_ino)
        unlink(frames->path);
    frames->path_bound = false;
}

static void paint(struct frames *frames, int slot)
{
    uint8_t payload[SHM_PAINT_LEN];
    struct shm_paint paint = {
        .producer = FRAMES_PRODUCER,
        .seq = frames->paint_seq + 1,
        .region_id = FRAMES_REGION,
        .offset = (uint64_t)slot * frames->slot_size,
        .width = frames->width,
        .height = frames->height,
        .stride = frames->width * 4,
        .format = FORMAT_BGRA8_SRGB,
    };
    wire_shm_paint_encode(&paint, payload);
    if (send_record(frames, CLASS_SURFACE_FRAMES, KIND_SHM_PAINT, payload, sizeof payload, -1) < 0)
        return;
    frames->paint_seq = paint.seq;
    frames->in_flight = true;
    frames->free_slot = slot ^ 1;
}

/* Paint the staged frame if the peer is ready for one. */
static void flush(struct frames *frames)
{
    if (frames->state == FRAMES_READY && frames->staged && !frames->in_flight) {
        frames->staged = false;
        paint(frames, frames->free_slot);
    }
}

static int on_accept(struct frames *frames)
{
    int fd = accept4(frames->listen_fd, NULL, NULL, SOCK_CLOEXEC);
    if (fd < 0)
        return (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED) ? 0 : -1;
    /* One connection: nobody else may attach, and no socket is left
     * behind should we die. */
    close(frames->listen_fd);
    frames->listen_fd = -1;
    unlink_path(frames);
    frames->conn_fd = fd;
    frames->record_seq = 0;
    uint8_t hello[64];
    size_t len = wire_hello_encode((uint32_t)getpid(), hello, sizeof hello);
    if (send_record(frames, CLASS_HELLO, KIND_HELLO, hello, (uint32_t)len, -1) < 0)
        return -1;
    frames->state = FRAMES_HANDSHAKE;
    return 0;
}

static int on_record(struct frames *frames, const struct wire_header *header, const uint8_t *payload)
{
    if (frames->state == FRAMES_HANDSHAKE) {
        const char *why = NULL;
        if (header->class_id != CLASS_HELLO || header->kind != KIND_HELLO) {
            why = "first record is not a hello";
        } else if (wire_hello_check(payload, header->len, &why) == 0) {
            uint8_t map[REGION_MAP_LEN];
            struct region_map region = { FRAMES_REGION, frames->slot_size * FRAMES_SLOTS };
            wire_region_map_encode(&region, map);
            if (send_record(frames, CLASS_SURFACE_FRAMES, KIND_REGION_MAP, map, sizeof map,
                            frames->memfd) < 0)
                return -1;
            frames->state = FRAMES_READY;
            flush(frames);
            return 0;
        }
        fprintf(stderr, "romacs-game-doom: refusing peer: %s\n", why);
        return -1;
    }
    if (header->class_id == CLASS_SURFACE_FRAMES && header->kind == KIND_ACK) {
        struct ack ack;
        if (wire_ack_decode(payload, header->len, &ack) < 0) {
            fprintf(stderr, "romacs-game-doom: malformed ACK\n");
            return -1;
        }
        if (ack.producer == FRAMES_PRODUCER && frames->in_flight && ack.seq == frames->paint_seq) {
            frames->in_flight = false;
            flush(frames);
        }
        return 0;
    }
    /* A record of a class or kind we do not use: not ours to act on. */
    return 0;
}

int frames_on_readable(struct frames *frames)
{
    if (frames->state == FRAMES_LISTENING)
        return on_accept(frames) < 0 ? (frames->state = FRAMES_CLOSED, -1) : 0;
    if (frames->state == FRAMES_CLOSED)
        return -1;
    size_t cap;
    uint8_t *space = decoder_space(&frames->decoder, &cap);
    ssize_t got = channel_receive(frames->conn_fd, space, cap);
    if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        return 0;
    if (got <= 0) {
        if (got < 0)
            fprintf(stderr, "romacs-game-doom: frame socket: %s\n", strerror(errno));
        frames->state = FRAMES_CLOSED;
        return -1;
    }
    decoder_commit(&frames->decoder, (size_t)got);
    struct wire_header header;
    const uint8_t *payload;
    int next;
    while ((next = decoder_next(&frames->decoder, &header, &payload)) == 1) {
        if (on_record(frames, &header, payload) < 0) {
            frames->state = FRAMES_CLOSED;
            return -1;
        }
    }
    if (next < 0) {
        fprintf(stderr, "romacs-game-doom: oversized record from peer\n");
        frames->state = FRAMES_CLOSED;
        return -1;
    }
    return frames->state == FRAMES_CLOSED ? -1 : 0;
}

void frames_present(struct frames *frames, const uint32_t *pixels)
{
    if (!frames->region || frames->state == FRAMES_CLOSED)
        return;
    uint32_t *slot = (uint32_t *)(frames->region + (size_t)frames->free_slot * frames->slot_size);
    size_t count = (size_t)frames->width * frames->height;
    /* 0x00RRGGBB in little-endian memory is B, G, R, 0: opaque BGRA8. */
    for (size_t i = 0; i < count; i++)
        slot[i] = pixels[i] | 0xff000000u;
    frames->staged = true;
    flush(frames);
}

void frames_close(struct frames *frames)
{
    if (frames->state == FRAMES_READY) {
        uint8_t unmap[REGION_UNMAP_LEN];
        wire_region_unmap_encode(FRAMES_REGION, unmap);
        send_record(frames, CLASS_SURFACE_FRAMES, KIND_REGION_UNMAP, unmap, sizeof unmap, -1);
    }
    frames->state = FRAMES_CLOSED;
    if (frames->conn_fd >= 0)
        close(frames->conn_fd);
    if (frames->listen_fd >= 0)
        close(frames->listen_fd);
    unlink_path(frames);
    if (frames->region)
        munmap(frames->region, frames->slot_size * FRAMES_SLOTS);
    if (frames->memfd >= 0)
        close(frames->memfd);
    frames->conn_fd = frames->listen_fd = frames->memfd = -1;
    frames->region = NULL;
}
