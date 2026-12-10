/* wire.h: romacs-record framing and surface-frames v1 payloads.
 *
 * Pure encoders and decoders, no I/O.  Byte-for-byte the layout of
 * Romacs's crates/romacs-record (header, hello) and its surface-frames
 * class.  Every integer is little-endian; a string is a u32le length then
 * its UTF-8 bytes. */
#ifndef ROMACS_DOOM_WIRE_H
#define ROMACS_DOOM_WIRE_H

#include <stddef.h>
#include <stdint.h>

#define WIRE_HEADER 16u
#define WIRE_MAX_PAYLOAD (16u << 20)

/* The words romacs-record hashes to agree on its layout. */
extern const char WIRE_FRAMING[];
/* FNV-1a 64 of WIRE_FRAMING, pinned by romacs-record's own tests. */
#define WIRE_FRAMING_HASH 0xf7089680e3aaab94ULL
#define WIRE_MAGIC "ROMACSR\n"

#define CLASS_HELLO 0
#define KIND_HELLO 0

#define CLASS_SURFACE_FRAMES 5
#define SURFACE_FRAMES_NAME "surface-frames"
#define SURFACE_FRAMES_VERSION 1
#define KIND_REGION_MAP 1
#define KIND_REGION_UNMAP 2
#define KIND_SHM_PAINT 3
#define KIND_ACK 5

enum pixel_format {
    FORMAT_RGBA8_SRGB = 1,
    FORMAT_BGRA8_SRGB = 2,
    FORMAT_RGBA8_UNORM = 3,
    FORMAT_BGRA8_UNORM = 4,
};

struct wire_header {
    uint64_t seq;
    uint16_t class_id;
    uint16_t kind;
    uint32_t len;
};

struct region_map {
    uint64_t region_id;
    uint64_t size;
};

struct shm_paint {
    uint64_t producer;
    uint64_t seq;
    uint64_t region_id;
    uint64_t offset;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
};

struct ack {
    uint64_t producer;
    uint64_t seq;
};

#define REGION_MAP_LEN 16u
#define REGION_UNMAP_LEN 8u
/* producer, seq, region_id, offset: u64; width, height, stride, format:
 * u32.  48 bytes, as romacs-record's ShmPaint. */
#define SHM_PAINT_LEN 48u
#define ACK_LEN 16u

uint64_t wire_fnv1a(const void *bytes, size_t len);

void wire_put_u16(uint8_t *out, uint16_t value);
void wire_put_u32(uint8_t *out, uint32_t value);
void wire_put_u64(uint8_t *out, uint64_t value);
uint16_t wire_get_u16(const uint8_t *in);
uint32_t wire_get_u32(const uint8_t *in);
uint64_t wire_get_u64(const uint8_t *in);

void wire_header_encode(const struct wire_header *header, uint8_t out[WIRE_HEADER]);
/* 0, or -1 when the header announces more than WIRE_MAX_PAYLOAD. */
int wire_header_decode(const uint8_t in[WIRE_HEADER], struct wire_header *header);

/* Our hello payload, speaking surface-frames v1 only, into OUT of CAP
 * bytes.  Returns its length, or 0 when CAP is too small. */
size_t wire_hello_encode(uint32_t pid, uint8_t *out, size_t cap);

/* Whether a peer hello PAYLOAD of LEN bytes has our magic and framing and
 * lists surface-frames (class 5, by that name) with version 1 in range.
 * Returns 0 when it does, else -1 with a reason in *WHY. */
int wire_hello_check(const uint8_t *payload, size_t len, const char **why);

void wire_region_map_encode(const struct region_map *map, uint8_t out[REGION_MAP_LEN]);
int wire_region_map_decode(const uint8_t *payload, size_t len, struct region_map *map);
void wire_region_unmap_encode(uint64_t region_id, uint8_t out[REGION_UNMAP_LEN]);
void wire_shm_paint_encode(const struct shm_paint *paint, uint8_t out[SHM_PAINT_LEN]);
int wire_shm_paint_decode(const uint8_t *payload, size_t len, struct shm_paint *paint);
void wire_ack_encode(const struct ack *ack, uint8_t out[ACK_LEN]);
int wire_ack_decode(const uint8_t *payload, size_t len, struct ack *ack);

#endif
