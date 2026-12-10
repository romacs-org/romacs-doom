/* wire.c: romacs-record framing and surface-frames v1 payloads. */
#include "wire.h"

#include <string.h>

const char WIRE_FRAMING[] =
    "romacs-record 1\n"
    "header: seq u64le, class u16le, kind u16le, len u32le\n"
    "fields: integers le; bytes and str behind a u32le length\n"
    "hello: class 0 kind 0; magic[8], framing u64le, epoch u64le, pid u32le, count u16le, "
    "count of (id u16le, min u16le, max u16le, name str)\n"
    "span: offset u64le, len u64le\n";

uint64_t wire_fnv1a(const void *bytes, size_t len)
{
    const uint8_t *p = bytes;
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < len; i++)
        hash = (hash ^ p[i]) * 0x00000100000001b3ULL;
    return hash;
}

void wire_put_u16(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
}

void wire_put_u32(uint8_t *out, uint32_t value)
{
    for (int i = 0; i < 4; i++)
        out[i] = (uint8_t)(value >> (8 * i));
}

void wire_put_u64(uint8_t *out, uint64_t value)
{
    for (int i = 0; i < 8; i++)
        out[i] = (uint8_t)(value >> (8 * i));
}

uint16_t wire_get_u16(const uint8_t *in)
{
    return (uint16_t)(in[0] | (in[1] << 8));
}

uint32_t wire_get_u32(const uint8_t *in)
{
    uint32_t value = 0;
    for (int i = 3; i >= 0; i--)
        value = (value << 8) | in[i];
    return value;
}

uint64_t wire_get_u64(const uint8_t *in)
{
    uint64_t value = 0;
    for (int i = 7; i >= 0; i--)
        value = (value << 8) | in[i];
    return value;
}

void wire_header_encode(const struct wire_header *header, uint8_t out[WIRE_HEADER])
{
    wire_put_u64(out, header->seq);
    wire_put_u16(out + 8, header->class_id);
    wire_put_u16(out + 10, header->kind);
    wire_put_u32(out + 12, header->len);
}

int wire_header_decode(const uint8_t in[WIRE_HEADER], struct wire_header *header)
{
    header->seq = wire_get_u64(in);
    header->class_id = wire_get_u16(in + 8);
    header->kind = wire_get_u16(in + 10);
    header->len = wire_get_u32(in + 12);
    return header->len > WIRE_MAX_PAYLOAD ? -1 : 0;
}

size_t wire_hello_encode(uint32_t pid, uint8_t *out, size_t cap)
{
    const size_t name_len = sizeof SURFACE_FRAMES_NAME - 1;
    const size_t len = 8 + 8 + 8 + 4 + 2 + (2 + 2 + 2 + 4 + name_len);
    if (cap < len)
        return 0;
    uint8_t *p = out;
    memcpy(p, WIRE_MAGIC, 8);
    p += 8;
    wire_put_u64(p, WIRE_FRAMING_HASH);
    p += 8;
    wire_put_u64(p, 0); /* epoch: we allocate no handles */
    p += 8;
    wire_put_u32(p, pid);
    p += 4;
    wire_put_u16(p, 1); /* one class */
    p += 2;
    wire_put_u16(p, CLASS_SURFACE_FRAMES);
    wire_put_u16(p + 2, SURFACE_FRAMES_VERSION);
    wire_put_u16(p + 4, SURFACE_FRAMES_VERSION);
    wire_put_u32(p + 6, (uint32_t)name_len);
    memcpy(p + 10, SURFACE_FRAMES_NAME, name_len);
    return len;
}

int wire_hello_check(const uint8_t *payload, size_t len, const char **why)
{
    if (len < 30 || memcmp(payload, WIRE_MAGIC, 8) != 0) {
        *why = "not a romacs-record hello";
        return -1;
    }
    if (wire_get_u64(payload + 8) != WIRE_FRAMING_HASH) {
        *why = "peer speaks another romacs-record framing";
        return -1;
    }
    uint16_t count = wire_get_u16(payload + 28);
    size_t at = 30;
    for (uint16_t i = 0; i < count; i++) {
        if (len - at < 10) {
            *why = "truncated hello";
            return -1;
        }
        uint16_t id = wire_get_u16(payload + at);
        uint16_t min = wire_get_u16(payload + at + 2);
        uint16_t max = wire_get_u16(payload + at + 4);
        uint32_t name_len = wire_get_u32(payload + at + 6);
        at += 10;
        if (len - at < name_len) {
            *why = "truncated hello";
            return -1;
        }
        const char *name = (const char *)payload + at;
        at += name_len;
        if (id != CLASS_SURFACE_FRAMES)
            continue;
        if (name_len != sizeof SURFACE_FRAMES_NAME - 1
            || memcmp(name, SURFACE_FRAMES_NAME, name_len) != 0) {
            *why = "peer's class 5 is not surface-frames";
            return -1;
        }
        if (min > SURFACE_FRAMES_VERSION || max < SURFACE_FRAMES_VERSION) {
            *why = "peer does not speak surface-frames v1";
            return -1;
        }
        return 0;
    }
    *why = "peer does not list surface-frames";
    return -1;
}

void wire_region_map_encode(const struct region_map *map, uint8_t out[REGION_MAP_LEN])
{
    wire_put_u64(out, map->region_id);
    wire_put_u64(out + 8, map->size);
}

int wire_region_map_decode(const uint8_t *payload, size_t len, struct region_map *map)
{
    if (len != REGION_MAP_LEN)
        return -1;
    map->region_id = wire_get_u64(payload);
    map->size = wire_get_u64(payload + 8);
    return 0;
}

void wire_region_unmap_encode(uint64_t region_id, uint8_t out[REGION_UNMAP_LEN])
{
    wire_put_u64(out, region_id);
}

void wire_shm_paint_encode(const struct shm_paint *paint, uint8_t out[SHM_PAINT_LEN])
{
    wire_put_u64(out, paint->producer);
    wire_put_u64(out + 8, paint->seq);
    wire_put_u64(out + 16, paint->region_id);
    wire_put_u64(out + 24, paint->offset);
    wire_put_u32(out + 32, paint->width);
    wire_put_u32(out + 36, paint->height);
    wire_put_u32(out + 40, paint->stride);
    wire_put_u32(out + 44, paint->format);
}

int wire_shm_paint_decode(const uint8_t *payload, size_t len, struct shm_paint *paint)
{
    if (len != SHM_PAINT_LEN)
        return -1;
    paint->producer = wire_get_u64(payload);
    paint->seq = wire_get_u64(payload + 8);
    paint->region_id = wire_get_u64(payload + 16);
    paint->offset = wire_get_u64(payload + 24);
    paint->width = wire_get_u32(payload + 32);
    paint->height = wire_get_u32(payload + 36);
    paint->stride = wire_get_u32(payload + 40);
    paint->format = wire_get_u32(payload + 44);
    return 0;
}

void wire_ack_encode(const struct ack *ack, uint8_t out[ACK_LEN])
{
    wire_put_u64(out, ack->producer);
    wire_put_u64(out + 8, ack->seq);
}

int wire_ack_decode(const uint8_t *payload, size_t len, struct ack *ack)
{
    if (len != ACK_LEN)
        return -1;
    ack->producer = wire_get_u64(payload);
    ack->seq = wire_get_u64(payload + 8);
    return 0;
}
