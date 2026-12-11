/* frames.c: a surface-frames v1 producer on a listening unix socket. */
#define _GNU_SOURCE
#include "frames.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

/* A sealed region of SIZE bytes as ID, mapped here.  0, or -1 with
 * nothing held. */
static int region_make(struct region *region, uint64_t id, size_t size)
{
    *region = (struct region){ .id = id, .fd = -1, .map = NULL, .size = size };
    region->fd = memfd_create("romacs-doom-fb", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (region->fd < 0)
        return -1;
    void *map = MAP_FAILED;
    /* romacs-record's reader refuses a region that could be resized under
     * its mapping. */
    if (ftruncate(region->fd, (off_t)size) == 0
        && fcntl(region->fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) == 0)
        map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, region->fd, 0);
    if (map == MAP_FAILED) {
        int saved = errno;
        close(region->fd);
        region->fd = -1;
        errno = saved;
        return -1;
    }
    region->map = map;
    return 0;
}

static void region_free(struct region *region)
{
    if (region->map)
        munmap(region->map, region->size);
    if (region->fd >= 0)
        close(region->fd);
    region->map = NULL;
    region->fd = -1;
}

static uint32_t *slot_pixels(const struct frames *frames, int slot)
{
    return (uint32_t *)(frames->region.map + (size_t)slot * frames->slot_size);
}

/* A region for WIDTH x HEIGHT output, as ID, with its fit of the source
 * and both slots black.  0, or -1 with nothing held. */
static int output_make(const struct frames *frames, uint32_t width, uint32_t height, uint64_t id,
                       struct region *region, struct scale *scale)
{
    size_t slot_size = (size_t)width * height * 4;
    if (scale_init(scale, frames->src_w, frames->src_h, width, height) < 0) {
        errno = ENOMEM;
        return -1;
    }
    if (region_make(region, id, slot_size * FRAMES_SLOTS) < 0) {
        scale_free(scale);
        return -1;
    }
    for (int slot = 0; slot < FRAMES_SLOTS; slot++)
        scale_clear(scale, (uint32_t *)(region->map + (size_t)slot * slot_size));
    return 0;
}

void frames_clamp_size(uint32_t *width, uint32_t *height)
{
    uint32_t w = *width, h = *height;
    w = w < FRAMES_MIN_EDGE ? FRAMES_MIN_EDGE : w > FRAMES_MAX_EDGE ? FRAMES_MAX_EDGE : w;
    h = h < FRAMES_MIN_EDGE ? FRAMES_MIN_EDGE : h > FRAMES_MAX_EDGE ? FRAMES_MAX_EDGE : h;
    if ((uint64_t)w * h > FRAMES_MAX_PIXELS) {
        double f = sqrt((double)FRAMES_MAX_PIXELS / ((double)w * h));
        w = (uint32_t)floor(w * f);
        h = (uint32_t)floor(h * f);
        while ((uint64_t)w * h > FRAMES_MAX_PIXELS)
            w--;
    }
    *width = w;
    *height = h;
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
    /* Whatever is at PATH already is not ours: never probed (a live
     * listener would take the probe for its peer), never removed. */
    if (bind_private(frames->listen_fd, &addr) < 0)
        return -1;
    struct stat st;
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
    frames->listen_fd = frames->conn_fd = -1;
    frames->region.fd = -1;
    frames->src_w = frames->width = width;
    frames->src_h = frames->height = height;
    frames->slot_size = (size_t)width * height * 4;
    decoder_init(&frames->decoder);
    frames->last = malloc(frames->slot_size);
    if (!frames->last)
        errno = ENOMEM;
    if (!frames->last || output_make(frames, width, height, 1, &frames->region, &frames->scale) < 0) {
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
        .region_id = frames->region.id,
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

static int send_map(struct frames *frames, const struct region *region)
{
    uint8_t map[REGION_MAP_LEN];
    wire_region_map_encode(&(struct region_map){ region->id, region->size }, map);
    return send_record(frames, CLASS_SURFACE_FRAMES, KIND_REGION_MAP, map, sizeof map, region->fd);
}

static int send_unmap(struct frames *frames, uint64_t id)
{
    uint8_t unmap[REGION_UNMAP_LEN];
    wire_region_unmap_encode(id, unmap);
    return send_record(frames, CLASS_SURFACE_FRAMES, KIND_REGION_UNMAP, unmap, sizeof unmap, -1);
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
            if (send_map(frames, &frames->region) < 0)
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

/* Fit the last frame presented into the free slot, to be painted. */
static void stage(struct frames *frames)
{
    scale_blit(&frames->scale, frames->last, slot_pixels(frames, frames->free_slot));
    frames->staged = true;
}

int frames_resize(struct frames *frames, uint32_t width, uint32_t height)
{
    frames_clamp_size(&width, &height);
    if (frames->state == FRAMES_CLOSED)
        return -1;
    if (width == frames->width && height == frames->height)
        return 0;
    struct region region;
    struct scale scale;
    if (output_make(frames, width, height, frames->region.id + 1, &region, &scale) < 0) {
        fprintf(stderr, "romacs-game-doom: no region for %ux%u: %s\n", width, height,
                strerror(errno));
        return -1;
    }
    /* A paint in flight reads the old region: the peer takes the records
     * in order, so it is done with it by the unmap, and its ACK still
     * frees the next paint.  Before the peer has a region, the new one
     * is simply the one it will be given. */
    if (frames->state == FRAMES_READY) {
        uint64_t old = frames->region.id;
        if (send_map(frames, &region) < 0 || send_unmap(frames, old) < 0) {
            region_free(&region);
            scale_free(&scale);
            return -1;
        }
    }
    region_free(&frames->region);
    scale_free(&frames->scale);
    frames->region = region;
    frames->scale = scale;
    frames->width = width;
    frames->height = height;
    frames->slot_size = (size_t)width * height * 4;
    frames->free_slot = 0;
    frames->staged = false;
    if (frames->have_last)
        stage(frames);
    flush(frames);
    return 0;
}

void frames_present(struct frames *frames, const uint32_t *pixels)
{
    if (!frames->region.map || frames->state == FRAMES_CLOSED)
        return;
    size_t bytes = (size_t)frames->src_w * frames->src_h * 4;
    if (frames->have_last && memcmp(frames->last, pixels, bytes) == 0)
        return;
    memcpy(frames->last, pixels, bytes);
    frames->have_last = true;
    stage(frames);
    flush(frames);
}

void frames_close(struct frames *frames)
{
    if (frames->state == FRAMES_READY)
        send_unmap(frames, frames->region.id);
    frames->state = FRAMES_CLOSED;
    if (frames->conn_fd >= 0)
        close(frames->conn_fd);
    if (frames->listen_fd >= 0)
        close(frames->listen_fd);
    unlink_path(frames);
    region_free(&frames->region);
    scale_free(&frames->scale);
    free(frames->last);
    frames->last = NULL;
    frames->have_last = false;
    frames->conn_fd = frames->listen_fd = -1;
}
