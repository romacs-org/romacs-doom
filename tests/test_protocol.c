/* test_protocol.c: the wire, the key map, the control channel, and the
 * real program end to end, driven as Romacs would drive it.
 *
 *   test_protocol PROGRAM
 *
 * With a WAD (ROMACS_DOOM_TEST_WAD, else ~/.local/share/romacs-game-doom/
 * freedoom1.wad) real Doom is driven too; without one that part is
 * skipped. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "channel.h"
#include "control.h"
#include "doomkeys.h"
#include "frames.h"
#include "input.h"
#include "keymap.h"
#include "scale.h"
#include "wire.h"

static int failures, checks;

#define CHECK(cond)                                                                   \
    do {                                                                              \
        checks++;                                                                     \
        if (!(cond)) {                                                                \
            failures++;                                                               \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                             \
    } while (0)

#define WIDTH 640u
#define HEIGHT 400u
#define SLOT ((uint64_t)WIDTH * HEIGHT * 4)

/* ---- wire ---------------------------------------------------------------- */

static void test_framing_hash(void)
{
    CHECK(wire_fnv1a(WIRE_FRAMING, strlen(WIRE_FRAMING)) == WIRE_FRAMING_HASH);
    /* romacs-record pins this value in hello.rs (`PINNED`). */
    CHECK(WIRE_FRAMING_HASH == 0xf7089680e3aaab94ULL);
    CHECK(wire_fnv1a("", 0) == 0xcbf29ce484222325ULL);
    CHECK(wire_fnv1a("a", 1) == 0xaf63dc4c8601ec8cULL);
}

static void test_header_golden(void)
{
    /* romacs-record's record.rs: the_header_is_sixteen_little_endian_bytes */
    const uint8_t want[16] = { 8, 7, 6, 5, 4, 3, 2, 1, 0x0b, 0x0a, 0x0d, 0x0c, 1, 0, 0, 0 };
    uint8_t got[16];
    struct wire_header h = { 0x0102030405060708ULL, 0x0a0b, 0x0c0d, 1 }, back;
    wire_header_encode(&h, got);
    CHECK(memcmp(got, want, 16) == 0);
    CHECK(wire_header_decode(got, &back) == 0);
    CHECK(back.seq == h.seq && back.class_id == h.class_id && back.kind == h.kind && back.len == 1);
    wire_put_u32(got + 12, WIRE_MAX_PAYLOAD + 1);
    CHECK(wire_header_decode(got, &back) < 0);
}

static void test_hello_golden(void)
{
    const uint8_t want[] = {
        'R', 'O', 'M', 'A', 'C', 'S', 'R', '\n',
        0x94, 0xab, 0xaa, 0xe3, 0x80, 0x96, 0x08, 0xf7, /* framing */
        0, 0, 0, 0, 0, 0, 0, 0,                         /* epoch */
        0x39, 0x30, 0, 0,                               /* pid 12345 */
        1, 0,                                           /* one class */
        5, 0, 1, 0, 1, 0,                               /* id 5, v1..v1 */
        14, 0, 0, 0, 's', 'u', 'r', 'f', 'a', 'c', 'e', '-', 'f', 'r', 'a', 'm', 'e', 's',
    };
    uint8_t got[64];
    size_t len = wire_hello_encode(12345, got, sizeof got);
    CHECK(len == sizeof want);
    CHECK(memcmp(got, want, sizeof want) == 0);
    CHECK(wire_hello_encode(1, got, 10) == 0);

    const char *why = NULL;
    CHECK(wire_hello_check(want, sizeof want, &why) == 0);
    uint8_t bad[sizeof want];
    memcpy(bad, want, sizeof bad);
    bad[8] ^= 1;
    CHECK(wire_hello_check(bad, sizeof bad, &why) < 0 && strstr(why, "framing"));
    memcpy(bad, want, sizeof bad);
    bad[32] = 2; /* min 2: v1 out of range */
    CHECK(wire_hello_check(bad, sizeof bad, &why) < 0 && strstr(why, "v1"));
    memcpy(bad, want, sizeof bad);
    bad[30] = 6; /* the class is not 5 */
    CHECK(wire_hello_check(bad, sizeof bad, &why) < 0 && strstr(why, "does not list"));
    CHECK(wire_hello_check(want, sizeof want - 3, &why) < 0 && strstr(why, "truncated"));

    /* Romacs's display lists browser-frames (4) before surface-frames. */
    uint8_t two[128];
    size_t at = 28;
    memcpy(two, want, at);
    wire_put_u16(two + at, 2);
    at += 2;
    const uint8_t browser[] = { 4, 0, 6, 0, 6, 0, 14, 0, 0, 0, 'b', 'r', 'o', 'w', 's', 'e', 'r',
                                '-', 'f', 'r', 'a', 'm', 'e', 's' };
    memcpy(two + at, browser, sizeof browser);
    at += sizeof browser;
    memcpy(two + at, want + 30, sizeof want - 30);
    at += sizeof want - 30;
    CHECK(wire_hello_check(two, at, &why) == 0);
}

static void test_payloads(void)
{
    uint8_t buf[64];
    struct region_map map = { 1, 2 * SLOT }, map2;
    wire_region_map_encode(&map, buf);
    CHECK(wire_region_map_decode(buf, REGION_MAP_LEN, &map2) == 0);
    CHECK(map2.region_id == 1 && map2.size == 2 * SLOT);
    CHECK(wire_region_map_decode(buf, REGION_MAP_LEN - 1, &map2) < 0);

    struct shm_paint p = { 1, 7, 1, SLOT, WIDTH, HEIGHT, WIDTH * 4, FORMAT_BGRA8_SRGB }, p2;
    wire_shm_paint_encode(&p, buf);
    CHECK(SHM_PAINT_LEN == 48);
    CHECK(wire_get_u32(buf + 44) == FORMAT_BGRA8_SRGB);
    CHECK(wire_shm_paint_decode(buf, SHM_PAINT_LEN, &p2) == 0);
    CHECK(memcmp(&p, &p2, sizeof p) == 0);

    struct ack a = { 1, 99 }, a2;
    wire_ack_encode(&a, buf);
    CHECK(wire_ack_decode(buf, ACK_LEN, &a2) == 0 && a2.producer == 1 && a2.seq == 99);
    CHECK(wire_ack_decode(buf, ACK_LEN + 1, &a2) < 0);
}

/* Read one record from FD within TIMEOUT_MS into HEADER and PAYLOAD (CAP
 * bytes), collecting descriptors into FDS.  1, 0 on timeout, -1 at end. */
static int read_record(int fd, struct decoder *d, struct wire_header *header, uint8_t *payload,
                       size_t cap, int *fds, size_t *nfds, int timeout_ms)
{
    for (;;) {
        const uint8_t *body;
        int next = decoder_next(d, header, &body);
        if (next < 0)
            return -1;
        if (next == 1) {
            if (header->len > cap)
                return -1;
            memcpy(payload, body, header->len);
            return 1;
        }
        struct pollfd pfd = { fd, POLLIN, 0 };
        if (poll(&pfd, 1, timeout_ms) <= 0)
            return 0;
        size_t space_cap, got_fds = 0;
        uint8_t *space = decoder_space(d, &space_cap);
        ssize_t n = channel_receive_fds(fd, space, space_cap, fds ? fds + *nfds : NULL,
                                        fds ? 4 - *nfds : 0, &got_fds);
        if (n <= 0)
            return -1;
        if (nfds)
            *nfds += got_fds;
        decoder_commit(d, (size_t)n);
    }
}

static void test_socketpair_roundtrip(void)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
    int memfd = memfd_create("test-region", MFD_CLOEXEC);
    CHECK(memfd >= 0 && ftruncate(memfd, 4096) == 0);
    uint8_t *w = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    CHECK(w != MAP_FAILED);
    memcpy(w + 100, "pixels", 6);

    uint8_t hello[64], map[REGION_MAP_LEN], paint[SHM_PAINT_LEN], ack[ACK_LEN];
    size_t hello_len = wire_hello_encode((uint32_t)getpid(), hello, sizeof hello);
    wire_region_map_encode(&(struct region_map){ 1, 4096 }, map);
    wire_shm_paint_encode(&(struct shm_paint){ 1, 1, 1, 100, 1, 1, 4, FORMAT_BGRA8_SRGB }, paint);
    wire_ack_encode(&(struct ack){ 1, 1 }, ack);
    CHECK(channel_send_record(sv[0], 0, CLASS_HELLO, KIND_HELLO, hello, (uint32_t)hello_len, -1) == 0);
    CHECK(channel_send_record(sv[0], 1, CLASS_SURFACE_FRAMES, KIND_REGION_MAP, map, sizeof map, memfd) == 0);
    CHECK(channel_send_record(sv[0], 2, CLASS_SURFACE_FRAMES, KIND_SHM_PAINT, paint, sizeof paint, -1) == 0);
    CHECK(channel_send_record(sv[1], 1, CLASS_SURFACE_FRAMES, KIND_ACK, ack, sizeof ack, -1) == 0);
    CHECK(channel_send(sv[0], (const uint8_t *)"", 0, memfd) < 0 && errno == EINVAL);

    struct decoder d;
    decoder_init(&d);
    struct wire_header h;
    uint8_t body[256];
    int fds[4];
    size_t nfds = 0;
    const char *why;
    CHECK(read_record(sv[1], &d, &h, body, sizeof body, fds, &nfds, 1000) == 1);
    CHECK(h.seq == 0 && h.class_id == 0 && h.kind == 0 && wire_hello_check(body, h.len, &why) == 0);
    CHECK(read_record(sv[1], &d, &h, body, sizeof body, fds, &nfds, 1000) == 1);
    struct region_map got_map;
    CHECK(h.seq == 1 && h.kind == KIND_REGION_MAP && wire_region_map_decode(body, h.len, &got_map) == 0);
    CHECK(got_map.size == 4096 && nfds == 1);
    if (nfds == 1) {
        CHECK(fcntl(fds[0], F_GETFD) & FD_CLOEXEC);
        const uint8_t *r = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fds[0], 0);
        CHECK(r != MAP_FAILED && memcmp(r + 100, "pixels", 6) == 0);
        w[100] = 'P'; /* shared, not copied */
        CHECK(r != MAP_FAILED && r[100] == 'P');
        munmap((void *)r, 4096);
        close(fds[0]);
    }
    CHECK(read_record(sv[1], &d, &h, body, sizeof body, NULL, NULL, 1000) == 1);
    struct shm_paint got_paint;
    CHECK(h.kind == KIND_SHM_PAINT && wire_shm_paint_decode(body, h.len, &got_paint) == 0);
    CHECK(got_paint.offset == 100 && got_paint.format == FORMAT_BGRA8_SRGB);

    struct decoder d2;
    decoder_init(&d2);
    CHECK(read_record(sv[0], &d2, &h, body, sizeof body, NULL, NULL, 1000) == 1);
    struct ack got_ack;
    CHECK(h.kind == KIND_ACK && wire_ack_decode(body, h.len, &got_ack) == 0 && got_ack.seq == 1);

    /* An oversized announcement makes the stream unusable, unread. */
    uint8_t big[WIRE_HEADER];
    wire_header_encode(&(struct wire_header){ 3, 5, 9, CHANNEL_MAX_RECORD + 1 }, big);
    CHECK(channel_send(sv[0], big, sizeof big, -1) == 0);
    CHECK(read_record(sv[1], &d, &h, body, sizeof body, NULL, NULL, 1000) == -1);

    munmap(w, 4096);
    close(memfd);
    close(sv[0]);
    close(sv[1]);
}

/* ---- keys and control ---------------------------------------------------- */

static uint8_t key_of(const char *code)
{
    int i = keymap_lookup(code);
    return i < 0 ? 0 : keymap_table[i].key;
}

static uint8_t typed_of(const char *code)
{
    int i = keymap_lookup(code);
    return i < 0 ? 0 : keymap_table[i].typed;
}

static void test_keymap(void)
{
    CHECK(key_of("ArrowUp") == KEY_UPARROW && key_of("KeyW") == KEY_UPARROW);
    CHECK(key_of("ArrowDown") == KEY_DOWNARROW && key_of("KeyS") == KEY_DOWNARROW);
    CHECK(key_of("ArrowLeft") == KEY_LEFTARROW && key_of("ArrowRight") == KEY_RIGHTARROW);
    CHECK(key_of("KeyA") == KEY_STRAFE_L && key_of("KeyD") == KEY_STRAFE_R);
    CHECK(key_of("ControlLeft") == KEY_FIRE && key_of("ControlRight") == KEY_FIRE);
    CHECK(key_of("KeyF") == KEY_FIRE && typed_of("KeyF") == 'f');
    CHECK(key_of("Space") == KEY_USE && key_of("KeyE") == KEY_USE);
    CHECK(key_of("ShiftLeft") == KEY_RSHIFT && key_of("ShiftRight") == KEY_RSHIFT);
    CHECK(key_of("AltLeft") == KEY_LALT && key_of("AltRight") == KEY_LALT);
    CHECK(key_of("Enter") == KEY_ENTER && key_of("Escape") == KEY_ESCAPE);
    CHECK(key_of("Tab") == KEY_TAB && key_of("Backspace") == KEY_BACKSPACE);
    CHECK(key_of("Minus") == '-' && key_of("Equal") == '=');
    CHECK(key_of("KeyY") == 'y' && key_of("KeyN") == 'n');
    CHECK(key_of("F1") == KEY_F1 && key_of("F11") == KEY_F11 && key_of("F12") == KEY_F12);
    char code[] = "Digit0";
    for (char c = '0'; c <= '9'; c++) {
        code[5] = c;
        CHECK(key_of(code) == (uint8_t)c && typed_of(code) == (uint8_t)c);
    }
    /* Every letter types itself, so cheats spell out. */
    char letter[] = "KeyA";
    for (char c = 'A'; c <= 'Z'; c++) {
        letter[3] = c;
        CHECK(typed_of(letter) == (uint8_t)(c - 'A' + 'a'));
    }
    CHECK(keymap_lookup("MetaLeft") < 0 && keymap_lookup("") < 0 && keymap_lookup("keyw") < 0);
}

static void test_input(void)
{
    struct input in;
    struct input_event e;
    input_init(&in);
    CHECK(input_key(&in, "KeyW", true, false) == 0);
    CHECK(input_pop(&in, &e) && e.pressed && e.key == KEY_UPARROW && e.typed == 'w');
    CHECK(input_key(&in, "KeyW", true, true) == 0); /* repeat */
    CHECK(input_pop(&in, &e) && e.pressed && e.key == KEY_UPARROW);
    CHECK(input_key(&in, "KeyW", false, false) == 0);
    CHECK(input_pop(&in, &e) && !e.pressed && e.key == KEY_UPARROW && e.typed == 0);
    CHECK(!input_pop(&in, &e));
    /* A release of a key never pressed here posts nothing. */
    input_key(&in, "KeyW", false, false);
    CHECK(!input_pop(&in, &e));
    CHECK(input_key(&in, "MetaLeft", true, false) < 0 && !input_pop(&in, &e));

    /* Both shifts: the key goes up with the last of them. */
    input_key(&in, "ShiftLeft", true, false);
    input_key(&in, "ShiftRight", true, false);
    input_key(&in, "ShiftLeft", false, false);
    int ups = 0, downs = 0;
    while (input_pop(&in, &e))
        e.pressed ? downs++ : ups++;
    CHECK(downs == 2 && ups == 0);
    input_key(&in, "ShiftRight", false, false);
    CHECK(input_pop(&in, &e) && !e.pressed && e.key == KEY_RSHIFT);

    /* Reset releases exactly what is held. */
    input_key(&in, "ControlLeft", true, false);
    input_key(&in, "ArrowLeft", true, false);
    input_key(&in, "KeyA", true, false);
    input_key(&in, "KeyA", false, false);
    while (input_pop(&in, &e))
        ;
    input_reset(&in);
    uint8_t released[4];
    int n = 0;
    while (input_pop(&in, &e) && n < 4)
        released[n++] = e.pressed ? 0 : e.key;
    CHECK(n == 2);
    CHECK((released[0] == KEY_FIRE && released[1] == KEY_LEFTARROW)
          || (released[0] == KEY_LEFTARROW && released[1] == KEY_FIRE));
    input_reset(&in);
    CHECK(!input_pop(&in, &e));

    /* DOOM-03: a repeat after a reset must not put the key down again. */
    input_init(&in);
    input_key(&in, "KeyW", true, false);
    input_reset(&in);
    while (input_pop(&in, &e))
        ;
    CHECK(input_key(&in, "KeyW", true, true) == 0);
    CHECK(!input_pop(&in, &e));
    input_key(&in, "KeyW", false, false);
    CHECK(!input_pop(&in, &e));
    /* ...and a fresh press after it is tracked, so its release goes. */
    input_key(&in, "KeyW", true, false);
    input_key(&in, "KeyW", true, true);
    input_reset(&in);
    int down = 0, up = 0;
    while (input_pop(&in, &e))
        e.pressed ? down++ : up++;
    CHECK(down == 2 && up == 1);

    /* A flood of repeats never crowds out the release. */
    input_init(&in);
    input_key(&in, "Enter", true, false);
    for (int i = 0; i < INPUT_QUEUE * 2; i++)
        input_key(&in, "Enter", true, true);
    input_key(&in, "Enter", false, false);
    n = 0;
    struct input_event last = { true, 0, 0 };
    while (input_pop(&in, &e)) {
        n++;
        last = e;
    }
    CHECK(n <= INPUT_QUEUE && n > INPUT_QUEUE / 2);
    CHECK(!last.pressed && last.key == KEY_ENTER);

    /* Many held keys and a full queue: reset still releases every one. */
    input_init(&in);
    int held = 0;
    for (int i = 0; i < keymap_size; i++)
        if (input_key(&in, keymap_table[i].code, true, false) == 0)
            held++;
    for (int i = 0; i < INPUT_QUEUE; i++)
        input_key(&in, "Space", true, true);
    input_reset(&in);
    uint8_t is_down[256] = { 0 };
    while (input_pop(&in, &e))
        is_down[e.key] = e.pressed;
    int stuck = 0;
    for (int k = 0; k < 256; k++)
        stuck += is_down[k];
    CHECK(held == keymap_size && in.held_count == 0 && stuck == 0);

    /* DOOM-04: Doom takes at most its ring's room a tic, in order; the
     * rest waits. */
    input_init(&in);
    for (int i = 0; i < 50; i++) {
        input_key(&in, "KeyQ", true, false);
        input_key(&in, "KeyQ", false, false);
    }
    struct input_event batch[63];
    CHECK(input_take(&in, batch, 63) == 63);
    CHECK(batch[0].pressed && !batch[1].pressed && batch[62].pressed);
    CHECK(input_take(&in, batch, 63) == 37);
    CHECK(!batch[0].pressed && !batch[36].pressed);
    CHECK(input_take(&in, batch, 63) == 0);
}

static int parse(const char *line, struct control_msg *msg)
{
    return control_parse(line, strlen(line), msg);
}

static void test_control_parse(void)
{
    struct control_msg m;
    CHECK(parse("{\"type\":\"key\",\"code\":\"KeyW\",\"pressed\":true}", &m) == 0);
    CHECK(m.type == CONTROL_KEY && strcmp(m.code, "KeyW") == 0 && m.pressed && !m.repeat);
    CHECK(parse(" { \"pressed\" : false , \"code\":\"Space\", \"type\":\"key\", \"repeat\":true } ", &m) == 0);
    CHECK(m.type == CONTROL_KEY && strcmp(m.code, "Space") == 0 && !m.pressed && m.repeat);
    CHECK(parse("{\"type\":\"key\",\"code\":\"Key\\u0057\",\"pressed\":true}", &m) < 0);
    CHECK(parse("{\"type\":\"key\",\"code\":\"A\\\"B\",\"pressed\":true}", &m) == 0 && strcmp(m.code, "A\"B") == 0);
    CHECK(parse("{\"type\":\"reset\"}", &m) == 0 && m.type == CONTROL_RESET);
    CHECK(parse("{\"type\":\"quit\"}", &m) == 0 && m.type == CONTROL_QUIT);
    /* Unknown scalar keys are ignored. */
    CHECK(parse("{\"type\":\"reset\",\"why\":\"focus\",\"n\":-1.5e3,\"x\":null}", &m) == 0 && m.type == CONTROL_RESET);
    /* Malformed */
    CHECK(parse("", &m) < 0);
    CHECK(parse("{", &m) < 0);
    CHECK(parse("{}", &m) < 0);
    CHECK(parse("[]", &m) < 0);
    CHECK(parse("{\"type\":\"jump\"}", &m) < 0);
    CHECK(parse("{\"type\":\"key\",\"code\":\"KeyW\"}", &m) < 0);           /* no pressed */
    CHECK(parse("{\"type\":\"key\",\"pressed\":true}", &m) < 0);            /* no code */
    CHECK(parse("{\"type\":\"key\",\"code\":7,\"pressed\":true}", &m) < 0);
    CHECK(parse("{\"type\":\"key\",\"code\":\"KeyW\",\"pressed\":\"yes\"}", &m) < 0);
    CHECK(parse("{\"type\":\"reset\"} trailing", &m) < 0);
    CHECK(parse("{\"type\":\"reset\",}", &m) < 0);
    CHECK(parse("{\"type\":\"reset\",\"nested\":{}}", &m) < 0);
    CHECK(parse("{\"type\":\"key\",\"code\":\"ThisCodeIsFarTooLongForAnyKeyboardKey\",\"pressed\":true}", &m) < 0);
    CHECK(parse("{\"type\":\"res\x01" "et\"}", &m) < 0);

    /* Resize: two whole numbers, bounded later by frames_clamp_size. */
    CHECK(parse("{\"type\":\"resize\",\"width\":1920,\"height\":1080}", &m) == 0);
    CHECK(m.type == CONTROL_RESIZE && m.width == 1920 && m.height == 1080);
    CHECK(parse("{\"height\":0,\"type\":\"resize\",\"width\":4294967295}", &m) == 0);
    CHECK(m.type == CONTROL_RESIZE && m.width == 4294967295u && m.height == 0);
    CHECK(parse("{\"type\":\"resize\",\"width\":1920}", &m) < 0);                 /* no height */
    CHECK(parse("{\"type\":\"resize\",\"width\":-1,\"height\":10}", &m) < 0);
    CHECK(parse("{\"type\":\"resize\",\"width\":1.5,\"height\":10}", &m) < 0);
    CHECK(parse("{\"type\":\"resize\",\"width\":1e3,\"height\":10}", &m) < 0);
    CHECK(parse("{\"type\":\"resize\",\"width\":4294967296,\"height\":10}", &m) < 0);
    CHECK(parse("{\"type\":\"resize\",\"width\":\"640\",\"height\":10}", &m) < 0);
    CHECK(parse("{\"type\":\"resize\",\"width\":null,\"height\":10}", &m) < 0);
}

struct seen {
    int keys, resets, quits;
    char last_code[CONTROL_MAX_CODE];
};

static void on_msg(const struct control_msg *msg, void *data)
{
    struct seen *s = data;
    if (msg->type == CONTROL_KEY) {
        s->keys++;
        strcpy(s->last_code, msg->code);
    }
    s->resets += msg->type == CONTROL_RESET;
    s->quits += msg->type == CONTROL_QUIT;
}

static void test_control_stream(void)
{
    struct control_reader r;
    struct seen s = { 0 };
    control_reader_init(&r);
    const char *stream = "{\"type\":\"key\",\"code\":\"KeyW\",\"pressed\":true}\n"
                         "\n"
                         "garbage\n"
                         "{\"type\":\"reset\"}\n"
                         "{\"type\":\"key\",\"code\":\"KeyS\",\"pre";
    int bad = control_feed(&r, stream, strlen(stream), on_msg, &s);
    CHECK(bad == 1 && s.keys == 1 && s.resets == 1);
    bad = control_feed(&r, "ssed\":false}\n{\"type\":\"quit\"}\n", 30, on_msg, &s);
    CHECK(bad == 0 && s.keys == 2 && strcmp(s.last_code, "KeyS") == 0 && s.quits == 1);

    /* An overlong line is dropped whole; the next one still parses. */
    char big[CONTROL_MAX_LINE * 2 + 1];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\n';
    CHECK(control_feed(&r, big, sizeof big, on_msg, &s) == 1);
    CHECK(control_feed(&r, "{\"type\":\"reset\"}\n", 17, on_msg, &s) == 0 && s.resets == 2);
}


/* ---- output size and scaling ---------------------------------------------- */

static void clamped(uint32_t w, uint32_t h, uint32_t *ow, uint32_t *oh)
{
    *ow = w;
    *oh = h;
    frames_clamp_size(ow, oh);
}

static void test_clamp(void)
{
    uint32_t w, h;
    clamped(1920, 1080, &w, &h);
    CHECK(w == 1920 && h == 1080);
    clamped(3840, 2160, &w, &h); /* 4K, double-buffered, fits 64 MiB */
    CHECK(w == 3840 && h == 2160);
    clamped(10, 0, &w, &h);
    CHECK(w == FRAMES_MIN_EDGE && h == FRAMES_MIN_EDGE);
    clamped(100000, 100, &w, &h);
    CHECK(w == FRAMES_MAX_EDGE && h == 100);
    /* 5K: shrunk by one factor to fit, its shape kept. */
    clamped(5120, 2880, &w, &h);
    CHECK(w == 3861 && h == 2172); /* romacs-doom.el's clamp gives the same */
    CHECK((uint64_t)w * h <= FRAMES_MAX_PIXELS && (uint64_t)w * h > FRAMES_MAX_PIXELS * 99 / 100);
    CHECK(w * 9 / 16 >= h - 1 && w * 9 / 16 <= h + 1);
    CHECK(2 * (uint64_t)w * h * 4 <= (uint64_t)64 << 20);
    clamped(UINT32_MAX, UINT32_MAX, &w, &h);
    CHECK(w == 2896 && h == 2896);
}

static uint32_t at(const uint32_t *dst, uint32_t stride, uint32_t x, uint32_t y)
{
    return dst[(size_t)y * stride + x];
}

/* A source whose every pixel is distinct: 0x00XXXYYY-ish, never black. */
static uint32_t *numbered_source(uint32_t w, uint32_t h)
{
    uint32_t *src = malloc((size_t)w * h * 4);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            src[(size_t)y * w + x] = (x << 12 | y) + 1;
    return src;
}

static void test_scale(void)
{
    uint32_t *src = numbered_source(WIDTH, HEIGHT);
    struct scale s;

    /* 1920x1080 (16:9): pillarboxed, 1728x1080 centred. */
    CHECK(scale_init(&s, WIDTH, HEIGHT, 1920, 1080) == 0);
    CHECK(s.w == 1728 && s.h == 1080 && s.x0 == 96 && s.y0 == 0);
    uint32_t *dst = malloc(1920u * 1080 * 4);
    memset(dst, 0x5a, 1920u * 1080 * 4);
    scale_clear(&s, dst);
    scale_blit(&s, src, dst);
    CHECK(at(dst, 1920, 0, 0) == SCALE_BLACK && at(dst, 1920, 95, 540) == SCALE_BLACK);
    CHECK(at(dst, 1920, 1824, 0) == SCALE_BLACK && at(dst, 1920, 1919, 1079) == SCALE_BLACK);
    CHECK(at(dst, 1920, 96, 0) == (src[0] | SCALE_BLACK));
    CHECK(at(dst, 1920, 1823, 1079) == (src[(size_t)HEIGHT * WIDTH - 1] | SCALE_BLACK));
    /* Nearest neighbour: output (x, y) shows the source pixel under its centre. */
    int exact = 1;
    for (uint32_t y = 0; y < 1080; y += 13)
        for (uint32_t x = 0; x < 1728; x += 17) {
            uint32_t sx = (uint32_t)((x + 0.5) * WIDTH / 1728), sy = (uint32_t)((y + 0.5) * HEIGHT / 1080);
            exact &= at(dst, 1920, 96 + x, y) == (src[(size_t)sy * WIDTH + sx] | SCALE_BLACK);
        }
    CHECK(exact);
    scale_free(&s);
    free(dst);

    /* A taller output is letterboxed: 640x600 puts 640x400 at y 100. */
    CHECK(scale_init(&s, WIDTH, HEIGHT, 640, 600) == 0);
    CHECK(s.w == 640 && s.h == 400 && s.x0 == 0 && s.y0 == 100);
    dst = malloc(640u * 600 * 4);
    scale_clear(&s, dst);
    scale_blit(&s, src, dst);
    CHECK(at(dst, 640, 320, 99) == SCALE_BLACK && at(dst, 640, 320, 500) == SCALE_BLACK);
    CHECK(memcmp(dst + 100 * 640, src, 4) != 0); /* alpha set */
    int same = 1;
    for (uint32_t i = 0; i < WIDTH * HEIGHT; i++)
        same &= dst[100 * 640 + i] == (src[i] | SCALE_BLACK);
    CHECK(same); /* 1:1 is a copy */
    scale_free(&s);
    free(dst);

    /* Exactly 2x: each source pixel a 2x2 block. */
    CHECK(scale_init(&s, WIDTH, HEIGHT, 1280, 800) == 0);
    dst = malloc(1280u * 800 * 4);
    scale_clear(&s, dst);
    scale_blit(&s, src, dst);
    int blocks = 1;
    for (uint32_t y = 0; y < 800; y += 7)
        for (uint32_t x = 0; x < 1280; x += 5)
            blocks &= at(dst, 1280, x, y) == (src[(y / 2) * WIDTH + x / 2] | SCALE_BLACK);
    CHECK(blocks);
    scale_free(&s);
    free(dst);

    /* Smaller than the source still fits. */
    CHECK(scale_init(&s, WIDTH, HEIGHT, 64, 64) == 0);
    CHECK(s.w == 64 && s.h == 40 && s.y0 == 12);
    scale_free(&s);

    /* Speed: a frame at 1920x1080 and at 4K, the margins already black. */
    const uint32_t sizes[][2] = { { 1920, 1080 }, { 3840, 2160 } };
    for (int i = 0; i < 2; i++) {
        uint32_t w = sizes[i][0], h = sizes[i][1];
        CHECK(scale_init(&s, WIDTH, HEIGHT, w, h) == 0);
        dst = malloc((size_t)w * h * 4);
        scale_clear(&s, dst);
        scale_blit(&s, src, dst);
        enum { RUNS = 50 };
        long start = 0;
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int r = 0; r < RUNS; r++)
            scale_blit(&s, src, dst);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        start = (t1.tv_sec - t0.tv_sec) * 1000000L + (t1.tv_nsec - t0.tv_nsec) / 1000;
        double ms = start / 1000.0 / RUNS;
        printf("scale_blit %ux%u: %.3f ms a frame\n", w, h, ms);
        CHECK(ms < 20.0); /* loose: a 35 Hz frame is 28 ms */
        scale_free(&s);
        free(dst);
    }
    free(src);
}

/* The next record on FD, of class surface-frames and KIND, into BODY;
 * its descriptor, if any, into *FD_OUT.  Whether it came. */
static int expect_record(int fd, struct decoder *d, uint16_t kind, uint8_t *body, int *fd_out)
{
    struct wire_header h;
    int fds[4];
    size_t nfds = 0;
    if (read_record(fd, d, &h, body, 256, fds, &nfds, 1000) != 1)
        return 0;
    if (fd_out)
        *fd_out = nfds ? fds[0] : -1;
    else
        for (size_t i = 0; i < nfds; i++)
            close(fds[i]);
    return h.class_id == CLASS_SURFACE_FRAMES && h.kind == kind;
}

static int connect_to(const char *path);

/* The producer in this process, against a peer on its socket: an equal
 * frame is not painted again, and a resize maps a new region, unmaps the
 * old one, and paints the last frame there, fitted and centred. */
static void test_frames_in_process(void)
{
    char dir[] = "/tmp/romacs-doom-unit.XXXXXX", path[128];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/frames.sock", dir);
    struct frames f;
    CHECK(frames_open(&f, path, WIDTH, HEIGHT) == 0);
    uint32_t *a = numbered_source(WIDTH, HEIGHT), *b = numbered_source(WIDTH, HEIGHT);
    b[0] = 0x123456;
    frames_present(&f, a); /* staged before anyone connects */

    int fd = connect_to(path);
    CHECK(fd >= 0 && frames_on_readable(&f) == 0 && f.state == FRAMES_HANDSHAKE);
    uint8_t hello[64], body[256];
    size_t len = wire_hello_encode((uint32_t)getpid(), hello, sizeof hello);
    CHECK(channel_send_record(fd, 0, CLASS_HELLO, KIND_HELLO, hello, (uint32_t)len, -1) == 0);
    CHECK(frames_on_readable(&f) == 0 && f.state == FRAMES_READY);
    struct decoder d;
    decoder_init(&d);
    struct wire_header h;
    CHECK(read_record(fd, &d, &h, body, sizeof body, NULL, NULL, 1000) == 1 && h.class_id == CLASS_HELLO);
    int region_fd = -1;
    struct region_map map;
    struct shm_paint paint;
    CHECK(expect_record(fd, &d, KIND_REGION_MAP, body, &region_fd));
    CHECK(wire_region_map_decode(body, REGION_MAP_LEN, &map) == 0 && map.region_id == 1 && map.size == 2 * SLOT);
    close(region_fd);
    CHECK(expect_record(fd, &d, KIND_SHM_PAINT, body, NULL));
    CHECK(wire_shm_paint_decode(body, SHM_PAINT_LEN, &paint) == 0 && paint.seq == 1 && paint.region_id == 1);

    uint64_t seq = 1;
    uint8_t ack[ACK_LEN];
    wire_ack_encode(&(struct ack){ 1, 1 }, ack);
    CHECK(channel_send_record(fd, seq++, CLASS_SURFACE_FRAMES, KIND_ACK, ack, sizeof ack, -1) == 0);
    CHECK(frames_on_readable(&f) == 0 && !f.in_flight);
    /* The same frame again: nothing to paint. */
    frames_present(&f, a);
    CHECK(read_record(fd, &d, &h, body, sizeof body, NULL, NULL, 50) == 0);
    frames_present(&f, b);
    CHECK(expect_record(fd, &d, KIND_SHM_PAINT, body, NULL));
    CHECK(wire_shm_paint_decode(body, SHM_PAINT_LEN, &paint) == 0 && paint.seq == 2);

    /* Resize with paint 2 in flight: the new region, then the old one's
     * unmap; the repaint waits for the ACK. */
    CHECK(frames_resize(&f, 1000, 400) == 0);
    CHECK(f.width == 1000 && f.height == 400 && f.region.id == 2);
    CHECK(expect_record(fd, &d, KIND_REGION_MAP, body, &region_fd));
    CHECK(wire_region_map_decode(body, REGION_MAP_LEN, &map) == 0);
    CHECK(map.region_id == 2 && map.size == 2ull * 1000 * 400 * 4 && region_fd >= 0);
    int seals = fcntl(region_fd, F_GET_SEALS);
    CHECK(seals >= 0 && (seals & (F_SEAL_SHRINK | F_SEAL_GROW)) == (F_SEAL_SHRINK | F_SEAL_GROW));
    CHECK(expect_record(fd, &d, KIND_REGION_UNMAP, body, NULL) && wire_get_u64(body) == 1);
    CHECK(read_record(fd, &d, &h, body, sizeof body, NULL, NULL, 50) == 0);
    wire_ack_encode(&(struct ack){ 1, 2 }, ack);
    CHECK(channel_send_record(fd, seq++, CLASS_SURFACE_FRAMES, KIND_ACK, ack, sizeof ack, -1) == 0);
    CHECK(frames_on_readable(&f) == 0);
    CHECK(expect_record(fd, &d, KIND_SHM_PAINT, body, NULL));
    CHECK(wire_shm_paint_decode(body, SHM_PAINT_LEN, &paint) == 0);
    CHECK(paint.seq == 3 && paint.region_id == 2 && paint.width == 1000 && paint.height == 400);
    CHECK(paint.stride == 4000 && paint.offset + 4000ull * 400 <= map.size);
    const uint8_t *view = mmap(NULL, map.size, PROT_READ, MAP_SHARED, region_fd, 0);
    CHECK(view != MAP_FAILED);
    if (view != MAP_FAILED) {
        const uint32_t *px = (const uint32_t *)(view + paint.offset);
        CHECK(px[0] == SCALE_BLACK && px[179] == SCALE_BLACK && px[1000 * 400 - 1] == SCALE_BLACK);
        CHECK(px[820] == SCALE_BLACK && px[819] == (b[WIDTH - 1] | SCALE_BLACK));
        CHECK(px[180] == (b[0] | SCALE_BLACK) && px[399 * 1000 + 180] == (b[399 * WIDTH] | SCALE_BLACK));
        munmap((void *)view, map.size);
    }
    close(region_fd);

    /* The same size again: nothing sent.  Closing unmaps region 2. */
    CHECK(frames_resize(&f, 1000, 400) == 0);
    CHECK(read_record(fd, &d, &h, body, sizeof body, NULL, NULL, 50) == 0);
    frames_close(&f);
    CHECK(expect_record(fd, &d, KIND_REGION_UNMAP, body, NULL) && wire_get_u64(body) == 2);
    close(fd);
    rmdir(dir);
    free(a);
    free(b);
}

/* ---- the program, end to end --------------------------------------------- */

struct child {
    pid_t pid;
    int in, out; /* its stdin (we write), its stdout (we read) */
    char dir[64];
    char path[128];
};

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* A fresh directory for a child, and the socket path in it. */
static int child_dir(struct child *c)
{
    strcpy(c->dir, "/tmp/romacs-doom-test.XXXXXX");
    if (!mkdtemp(c->dir))
        return -1;
    snprintf(c->path, sizeof c->path, "%s/frames.sock", c->dir);
    return 0;
}

static int child_start(struct child *c, const char *program, const char *const *extra);

static int spawn(struct child *c, const char *program, const char *const *extra)
{
    return child_dir(c) < 0 ? -1 : child_start(c, program, extra);
}

static int child_start(struct child *c, const char *program, const char *const *extra)
{
    int in[2], out[2];
    if (pipe2(in, O_CLOEXEC) < 0 || pipe2(out, O_CLOEXEC) < 0)
        return -1;
    c->pid = fork();
    if (c->pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        char log[128];
        snprintf(log, sizeof log, "%s/stderr.log", c->dir);
        int err = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (err >= 0)
            dup2(err, 2);
        if (chdir(c->dir) < 0)
            _exit(127);
        const char *argv[16] = { program, "--frame-socket", c->path };
        int n = 3;
        for (; extra && *extra && n < 15; extra++)
            argv[n++] = *extra;
        argv[n] = NULL;
        execv(program, (char *const *)argv);
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    c->in = in[1];
    c->out = out[0];
    return c->pid > 0 ? 0 : -1;
}

/* Everything the child printed on stdout within TIMEOUT_MS, until EOF or
 * a newline when UNTIL_NEWLINE. */
static size_t read_out(struct child *c, char *buf, size_t cap, int timeout_ms, int until_newline)
{
    size_t len = 0;
    long end = now_ms() + timeout_ms;
    while (len + 1 < cap) {
        long left = end - now_ms();
        struct pollfd p = { c->out, POLLIN, 0 };
        if (left <= 0 || poll(&p, 1, (int)left) <= 0)
            break;
        ssize_t n = read(c->out, buf + len, 1);
        if (n <= 0)
            break;
        len += (size_t)n;
        if (until_newline && buf[len - 1] == '\n')
            break;
    }
    buf[len] = '\0';
    return len;
}

/* Wait up to TIMEOUT_MS for the child; its exit status, or -1 (killed). */
static int reap(struct child *c, int timeout_ms)
{
    long end = now_ms() + timeout_ms;
    int status;
    while (now_ms() < end) {
        pid_t r = waitpid(c->pid, &status, WNOHANG);
        if (r == c->pid)
            return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        usleep(10000);
    }
    kill(c->pid, SIGKILL);
    waitpid(c->pid, &status, 0);
    return -1;
}

static void cleanup_child(struct child *c)
{
    char path[160];
    if (c->in >= 0)
        close(c->in);
    close(c->out);
    snprintf(path, sizeof path, "%s/stderr.log", c->dir);
    unlink(path);
    unlink(c->path);
    /* Doom leaves its config behind in its working directory. */
    snprintf(path, sizeof path, "rm -rf '%s'", c->dir);
    if (system(path) != 0)
        fprintf(stderr, "warning: could not remove %s\n", c->dir);
}

static int connect_to(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    strcpy(addr.sun_path, path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* A listening socket at PATH, or -1. */
static int listen_at(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    strcpy(addr.sun_path, path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(fd, 1) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_line(struct child *c, const char *line)
{
    size_t len = strlen(line);
    return write(c->in, line, len) == (ssize_t)len ? 0 : -1;
}

/* A fake Romacs: one connection with the frame region mapped. */
struct peer {
    int fd;
    struct decoder d;
    const uint8_t *region;
    uint64_t size;
    uint64_t seq;       /* our next record seq */
    uint64_t their_seq; /* the producer's last record seq */
    int seq_ok;         /* its record seqs went 0, 1, 2, ... */
};

/* Connect P to C, whose first region is REGION, for WIDTH x HEIGHT
 * frames. */
static int peer_connect_at(struct peer *p, struct child *c, uint64_t region, uint32_t width,
                           uint32_t height)
{
    char line[256];
    read_out(c, line, sizeof line, 3000, 1);
    char want[256];
    snprintf(want, sizeof want,
             "{\"type\":\"ready\",\"frame_socket\":\"%s\",\"width\":640,\"height\":400}\n", c->path);
    CHECK(strcmp(line, want) == 0);
    struct stat st;
    CHECK(stat(c->path, &st) == 0 && S_ISSOCK(st.st_mode) && (st.st_mode & 0777) == 0600);

    memset(p, 0, sizeof *p);
    decoder_init(&p->d);
    p->fd = connect_to(c->path);
    CHECK(p->fd >= 0);
    if (p->fd < 0)
        return -1;
    uint8_t hello[64];
    size_t len = wire_hello_encode((uint32_t)getpid(), hello, sizeof hello);
    CHECK(channel_send_record(p->fd, 0, CLASS_HELLO, KIND_HELLO, hello, (uint32_t)len, -1) == 0);
    p->seq = 1;
    p->seq_ok = 1;

    struct wire_header h;
    uint8_t body[256];
    int fds[4];
    size_t nfds = 0;
    const char *why = "";
    CHECK(read_record(p->fd, &p->d, &h, body, sizeof body, fds, &nfds, 3000) == 1);
    CHECK(h.seq == 0 && h.class_id == CLASS_HELLO && wire_hello_check(body, h.len, &why) == 0);
    CHECK(read_record(p->fd, &p->d, &h, body, sizeof body, fds, &nfds, 3000) == 1);
    struct region_map map = { 0, 0 };
    CHECK(h.seq == 1 && h.class_id == CLASS_SURFACE_FRAMES && h.kind == KIND_REGION_MAP);
    p->their_seq = 1;
    CHECK(wire_region_map_decode(body, h.len, &map) == 0 && map.region_id == region
          && map.size == 2ull * width * height * 4);
    CHECK(nfds == 1);
    if (nfds != 1)
        return -1;
    /* romacs-record's RegionReader refuses an unsealed region. */
    int seals = fcntl(fds[0], F_GET_SEALS);
    CHECK(seals >= 0 && (seals & (F_SEAL_SHRINK | F_SEAL_GROW)) == (F_SEAL_SHRINK | F_SEAL_GROW));
    CHECK(fstat(fds[0], &st) == 0 && (uint64_t)st.st_size == map.size);
    p->region = mmap(NULL, map.size, PROT_READ, MAP_SHARED, fds[0], 0);
    CHECK(p->region != MAP_FAILED);
    p->size = map.size;
    close(fds[0]);
    /* Connected: the socket is gone from the file system. */
    CHECK(stat(c->path, &st) < 0 && errno == ENOENT);
    return p->region == MAP_FAILED ? -1 : 0;
}

static int peer_connect(struct peer *p, struct child *c)
{
    return peer_connect_at(p, c, 1, WIDTH, HEIGHT);
}

static int peer_paint(struct peer *p, struct shm_paint *paint, int timeout_ms)
{
    struct wire_header h;
    uint8_t body[256];
    long end = now_ms() + timeout_ms;
    for (;;) {
        long left = end - now_ms();
        if (left <= 0)
            return 0;
        int r = read_record(p->fd, &p->d, &h, body, sizeof body, NULL, NULL, (int)left);
        if (r <= 0)
            return r;
        p->seq_ok &= h.seq == ++p->their_seq;
        if (h.class_id == CLASS_SURFACE_FRAMES && h.kind == KIND_SHM_PAINT)
            return wire_shm_paint_decode(body, h.len, paint) == 0 ? 1 : -1;
    }
}

static void peer_ack(struct peer *p, uint64_t seq)
{
    uint8_t ack[ACK_LEN];
    wire_ack_encode(&(struct ack){ 1, seq }, ack);
    CHECK(channel_send_record(p->fd, p->seq++, CLASS_SURFACE_FRAMES, KIND_ACK, ack, sizeof ack, -1) == 0);
}

static uint32_t pixel(const struct peer *p, const struct shm_paint *paint, uint32_t x, uint32_t y)
{
    uint32_t v;
    memcpy(&v, p->region + paint->offset + (uint64_t)y * paint->stride + x * 4, 4);
    return v;
}

static void check_paint_at(const struct peer *p, const struct shm_paint *paint, uint64_t seq,
                           uint64_t region, uint32_t width, uint32_t height)
{
    uint64_t slot = (uint64_t)width * height * 4;
    CHECK(paint->producer == 1 && paint->seq == seq && paint->region_id == region);
    CHECK(paint->width == width && paint->height == height && paint->stride == width * 4);
    CHECK(paint->format == FORMAT_BGRA8_SRGB);
    CHECK(paint->offset == 0 || paint->offset == slot);
    CHECK(paint->offset + (uint64_t)paint->stride * paint->height <= p->size);
    int opaque = 1;
    for (uint32_t y = 0; y < height; y += 37)
        for (uint32_t x = 0; x < width; x += 41)
            opaque &= (pixel(p, paint, x, y) >> 24) == 0xff;
    CHECK(opaque);
}

static void check_paint(const struct peer *p, const struct shm_paint *paint, uint64_t seq)
{
    check_paint_at(p, paint, seq, 1, WIDTH, HEIGHT);
}

static void test_pattern_end_to_end(const char *program)
{
    static const char *const args[] = { "--test-pattern", NULL };
    struct child c;
    struct peer p;
    CHECK(spawn(&c, program, args) == 0);
    if (peer_connect(&p, &c) < 0)
        goto out;

    struct shm_paint a, b;
    CHECK(peer_paint(&p, &a, 2000) == 1);
    check_paint(&p, &a, 1);
    /* Unacknowledged, no second paint goes. */
    CHECK(peer_paint(&p, &b, 200) == 0);
    peer_ack(&p, a.seq);
    CHECK(peer_paint(&p, &b, 1000) == 1);
    check_paint(&p, &b, 2);
    CHECK(b.offset != a.offset);
    /* A stale or foreign ACK frees nothing. */
    peer_ack(&p, 1);
    CHECK(peer_paint(&p, &a, 200) == 0);

    /* The square starts centred; held ArrowRight moves it. */
    uint32_t cx = (WIDTH - 32) / 2 + 2, cy = (HEIGHT - 32) / 2 + 2;
    CHECK((pixel(&p, &b, cx, cy) & 0xffffffu) == 0xffffffu);
    CHECK(send_line(&c, "{\"type\":\"key\",\"code\":\"ArrowRight\",\"pressed\":true,\"repeat\":false}\n") == 0);
    struct shm_paint last = b;
    long end = now_ms() + 400;
    while (now_ms() < end) {
        peer_ack(&p, last.seq);
        if (peer_paint(&p, &last, 500) != 1)
            break;
    }
    CHECK(send_line(&c, "{\"type\":\"reset\"}\nnot json\n") == 0);
    CHECK((pixel(&p, &last, cx, cy) & 0xffffffu) != 0xffffffu);
    CHECK(last.seq > b.seq + 5);
    CHECK(p.seq_ok);

    /* Stdout carried the ready line and nothing since, and is still
     * open: a closed one reads as readable forever, and GNU Emacs spins
     * on it. */
    char extra[64];
    CHECK(read_out(&c, extra, sizeof extra, 50, 0) == 0);
    struct pollfd out = { c.out, POLLIN, 0 };
    CHECK(poll(&out, 1, 50) == 0);

    /* Stdin's end ends the program, cleanly. */
    close(c.in);
    c.in = -1;
    CHECK(reap(&c, 3000) == 0);
    CHECK(read_out(&c, extra, sizeof extra, 100, 0) == 0);
    /* The peer sees REGION_UNMAP, then the end. */
    struct wire_header h;
    uint8_t body[64];
    int r, unmapped = 0;
    while ((r = read_record(p.fd, &p.d, &h, body, sizeof body, NULL, NULL, 1000)) == 1)
        unmapped |= h.kind == KIND_REGION_UNMAP && h.len == 8 && wire_get_u64(body) == 1;
    CHECK(unmapped && r == -1);
    munmap((void *)p.region, p.size);
    close(p.fd);
out:
    cleanup_child(&c);
}


/* A resize line: the program maps a 1000x400 region as 2, unmaps 1, and
 * paints the pattern there pillarboxed, its centre square where the
 * source's centre lands. */
static void test_pattern_resize(const char *program)
{
    static const char *const args[] = { "--test-pattern", NULL };
    struct child c;
    struct peer p;
    CHECK(spawn(&c, program, args) == 0);
    if (peer_connect(&p, &c) < 0)
        goto out;
    struct shm_paint a, b;
    CHECK(peer_paint(&p, &a, 2000) == 1);
    CHECK(send_line(&c, "{\"type\":\"resize\",\"width\":1000,\"height\":400}\n") == 0);
    uint8_t body[256];
    int region_fd = -1;
    struct region_map map = { 0, 0 };
    CHECK(expect_record(p.fd, &p.d, KIND_REGION_MAP, body, &region_fd));
    CHECK(wire_region_map_decode(body, REGION_MAP_LEN, &map) == 0 && map.region_id == 2);
    CHECK(map.size == 2ull * 1000 * 400 * 4 && region_fd >= 0);
    CHECK(expect_record(p.fd, &p.d, KIND_REGION_UNMAP, body, NULL) && wire_get_u64(body) == 1);
    munmap((void *)p.region, p.size);
    p.region = mmap(NULL, map.size, PROT_READ, MAP_SHARED, region_fd, 0);
    p.size = map.size;
    close(region_fd);
    CHECK(p.region != MAP_FAILED);
    if (p.region == MAP_FAILED)
        goto out;
    peer_ack(&p, a.seq);
    CHECK(peer_paint(&p, &b, 1000) == 1);
    check_paint_at(&p, &b, a.seq + 1, 2, 1000, 400);
    CHECK(pixel(&p, &b, 10, 200) == SCALE_BLACK && pixel(&p, &b, 990, 200) == SCALE_BLACK);
    CHECK((pixel(&p, &b, 180 + WIDTH / 2, HEIGHT / 2) & 0xffffffu) == 0xffffffu);
    /* Out of bounds: clamped, not refused. */
    CHECK(send_line(&c, "{\"type\":\"resize\",\"width\":1,\"height\":99999999}\n") == 0);
    CHECK(expect_record(p.fd, &p.d, KIND_REGION_MAP, body, &region_fd));
    CHECK(wire_region_map_decode(body, REGION_MAP_LEN, &map) == 0 && map.region_id == 3);
    CHECK(map.size == 2ull * FRAMES_MIN_EDGE * FRAMES_MAX_EDGE * 4);
    close(region_fd);
    close(c.in);
    c.in = -1;
    CHECK(reap(&c, 3000) == 0);
    munmap((void *)p.region, p.size);
    close(p.fd);
out:
    cleanup_child(&c);
}

/* A resize before Romacs connects changes the region it is first given. */
static void test_pattern_resize_early(const char *program)
{
    static const char *const args[] = { "--test-pattern", NULL };
    struct child c;
    struct peer p;
    CHECK(spawn(&c, program, args) == 0);
    /* The ready line is read by peer_connect_at; the resize waits behind
     * it in the pipe, and is read well before the connection. */
    CHECK(send_line(&c, "{\"type\":\"resize\",\"width\":640,\"height\":600}\n") == 0);
    usleep(200000);
    if (peer_connect_at(&p, &c, 2, 640, 600) == 0) {
        struct shm_paint paint;
        CHECK(peer_paint(&p, &paint, 2000) == 1);
        check_paint_at(&p, &paint, 1, 2, 640, 600);
        CHECK(pixel(&p, &paint, 320, 50) == SCALE_BLACK && pixel(&p, &paint, 320, 550) == SCALE_BLACK);
        CHECK((pixel(&p, &paint, WIDTH / 2, 100 + HEIGHT / 2) & 0xffffffu) == 0xffffffu);
        close(c.in);
        c.in = -1;
        CHECK(reap(&c, 3000) == 0);
        munmap((void *)p.region, p.size);
        close(p.fd);
    }
    cleanup_child(&c);
}

static void test_exit_paths(const char *program)
{
    static const char *const args[] = { "--test-pattern", NULL };
    struct child c;
    struct peer p;
    char line[256];
    struct stat st;

    /* Romacs closes the frame socket. */
    CHECK(spawn(&c, program, args) == 0);
    if (peer_connect(&p, &c) == 0) {
        close(p.fd);
        CHECK(reap(&c, 3000) == 0);
        munmap((void *)p.region, p.size);
    }
    cleanup_child(&c);

    /* A quit message. */
    CHECK(spawn(&c, program, args) == 0);
    if (peer_connect(&p, &c) == 0) {
        CHECK(send_line(&c, "{\"type\":\"quit\"}\n") == 0);
        CHECK(reap(&c, 3000) == 0);
        munmap((void *)p.region, p.size);
        close(p.fd);
    }
    cleanup_child(&c);

    /* Stdin ends before anyone connects: the socket is removed. */
    CHECK(spawn(&c, program, args) == 0);
    read_out(&c, line, sizeof line, 3000, 1);
    CHECK(strstr(line, "\"ready\"") != NULL);
    CHECK(stat(c.path, &st) == 0);
    close(c.in);
    c.in = -1;
    CHECK(reap(&c, 3000) == 0);
    CHECK(stat(c.path, &st) < 0 && errno == ENOENT);
    cleanup_child(&c);

    /* SIGTERM: a clean exit, the socket removed. */
    CHECK(spawn(&c, program, args) == 0);
    read_out(&c, line, sizeof line, 3000, 1);
    kill(c.pid, SIGTERM);
    CHECK(reap(&c, 3000) == 0);
    CHECK(stat(c.path, &st) < 0 && errno == ENOENT);
    cleanup_child(&c);

    /* A peer of another framing is refused. */
    CHECK(spawn(&c, program, args) == 0);
    read_out(&c, line, sizeof line, 3000, 1);
    int fd = connect_to(c.path);
    uint8_t hello[64];
    size_t len = wire_hello_encode(1, hello, sizeof hello);
    hello[8] ^= 1;
    CHECK(fd >= 0 && channel_send_record(fd, 0, 0, 0, hello, (uint32_t)len, -1) == 0);
    CHECK(reap(&c, 3000) == 0);
    close(fd);
    cleanup_child(&c);

    /* Doom without a usable IWAD fails at once, on stderr, cleaning up. */
    static const char *const missing[] = { "-iwad", "/nonexistent/doom.wad", NULL };
    static const char *const garbage[] = { "-iwad", "/etc/hostname", NULL };
    const char *const *bad_wads[] = { missing, garbage };
    for (int i = 0; i < 2; i++) {
        CHECK(spawn(&c, program, bad_wads[i]) == 0);
        read_out(&c, line, sizeof line, 3000, 1);
        CHECK(strstr(line, "\"ready\"") != NULL);
        int status = reap(&c, 3000);
        CHECK(status > 0);
        CHECK(stat(c.path, &st) < 0 && errno == ENOENT);
        char log[160], text[4096] = "";
        snprintf(log, sizeof log, "%s/stderr.log", c.dir);
        FILE *f = fopen(log, "r");
        size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
        text[n] = '\0';
        if (f)
            fclose(f);
        CHECK(n > 0);
        cleanup_child(&c);
    }

    /* DOOM-06: a second instance on the same path is refused, and the
     * first, untouched, still serves its real peer. */
    struct child first, second;
    CHECK(spawn(&first, program, args) == 0);
    long until = now_ms() + 3000;
    while (stat(first.path, &st) < 0 && now_ms() < until)
        usleep(10000);
    second = first;
    CHECK(child_start(&second, program, args) == 0);
    CHECK(read_out(&second, line, sizeof line, 3000, 0) == 0); /* no ready line */
    CHECK(reap(&second, 3000) == 1);
    close(second.in);
    close(second.out);
    CHECK(waitpid(first.pid, NULL, WNOHANG) == 0); /* still running */
    if (peer_connect(&p, &first) == 0) {
        struct shm_paint paint;
        CHECK(peer_paint(&p, &paint, 2000) == 1);
        check_paint(&p, &paint, 1);
        close(first.in);
        first.in = -1;
        CHECK(reap(&first, 3000) == 0);
        munmap((void *)p.region, p.size);
        close(p.fd);
    }
    cleanup_child(&first);

    /* A socket a dead listener left behind is not ours either. */
    CHECK(child_dir(&c) == 0);
    int other = listen_at(c.path);
    close(other);
    CHECK(child_start(&c, program, args) == 0);
    CHECK(reap(&c, 3000) == 1);
    CHECK(stat(c.path, &st) == 0 && S_ISSOCK(st.st_mode));
    cleanup_child(&c);

    /* Not a socket: refused, untouched. */
    CHECK(child_dir(&c) == 0);
    FILE *plain = fopen(c.path, "w");
    if (plain) {
        fputs("mine", plain);
        fclose(plain);
    }
    CHECK(child_start(&c, program, args) == 0);
    CHECK(reap(&c, 3000) == 1);
    CHECK(stat(c.path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 4);
    cleanup_child(&c);

    /* A socket that took our path's place is not ours to remove. */
    CHECK(spawn(&c, program, args) == 0);
    read_out(&c, line, sizeof line, 3000, 1);
    unlink(c.path);
    other = listen_at(c.path);
    CHECK(other >= 0);
    close(c.in);
    c.in = -1;
    CHECK(reap(&c, 3000) == 0);
    CHECK(stat(c.path, &st) == 0 && S_ISSOCK(st.st_mode));
    close(other);
    cleanup_child(&c);

    /* No socket path: usage, status 2. */
    c.dir[0] = '\0';
    pid_t pid = fork();
    if (pid == 0) {
        int null = open("/dev/null", O_WRONLY);
        dup2(null, 2);
        execl(program, program, "--test-pattern", (char *)NULL);
        _exit(127);
    }
    int status;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 2);
}

static const char *find_wad(char *buf, size_t cap)
{
    const char *env = getenv("ROMACS_DOOM_TEST_WAD");
    if (env && *env)
        return env;
    const char *home = getenv("HOME");
    if (!home)
        return NULL;
    snprintf(buf, cap, "%s/.local/share/romacs-game-doom/freedoom1.wad", home);
    return access(buf, R_OK) == 0 ? buf : NULL;
}

/* CPU time PID has used, in clock ticks. */
static long cpu_ticks(pid_t pid)
{
    char path[64], text[1024];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[n] = '\0';
    const char *after = strrchr(text, ')');
    unsigned long utime = 0, stime = 0;
    if (!after || sscanf(after + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &utime,
                         &stime) != 2)
        return -1;
    return (long)(utime + stime);
}

static void test_doom_end_to_end(const char *program)
{
    char buf[512];
    const char *wad = find_wad(buf, sizeof buf);
    if (!wad) {
        printf("skipped: real Doom (no WAD; run `make fetch-freedoom` or set ROMACS_DOOM_TEST_WAD)\n");
        return;
    }
    /* In a level, turning: every tic shows a new frame.  An unchanged
     * frame (the title screen) is painted once. */
    const char *args[] = { "-iwad", wad, "-warp", "1", "1", NULL };
    struct child c;
    struct peer p;
    CHECK(spawn(&c, program, args) == 0);
    if (peer_connect(&p, &c) < 0)
        goto out;
    CHECK(send_line(&c, "{\"type\":\"key\",\"code\":\"ArrowLeft\",\"pressed\":true}\n") == 0);
    struct shm_paint paint = { 0 };
    int frames = 0, lit = 0;
    long cpu = cpu_ticks(c.pid);
    long end = now_ms() + 2000;
    while (now_ms() < end && peer_paint(&p, &paint, 1000) == 1) {
        frames++;
        check_paint(&p, &paint, (uint64_t)frames);
        peer_ack(&p, paint.seq);
    }
    for (uint32_t y = 0; y < HEIGHT; y += 7)
        for (uint32_t x = 0; x < WIDTH; x += 7)
            lit += (pixel(&p, &paint, x, y) & 0xffffffu) != 0;
    cpu = cpu_ticks(c.pid) - cpu;
    double busy = 100.0 * (double)cpu / (double)sysconf(_SC_CLK_TCK) / 2.0;
    printf("real Doom: %d frames in 2 s, %d of %u sampled pixels lit, %.0f%% of a CPU\n", frames,
           lit, (HEIGHT / 7 + 1) * (WIDTH / 7 + 1), busy);
    CHECK(busy < 80.0); /* loose: it sleeps between tics, it does not spin */
    CHECK(frames >= 20 && frames <= 75); /* turning, at Doom's 35 tics a second */
    CHECK(lit > 100);
    /* Menu keys and a reset flow through without killing it. */
    CHECK(send_line(&c, "{\"type\":\"key\",\"code\":\"Escape\",\"pressed\":true}\n"
                        "{\"type\":\"key\",\"code\":\"Escape\",\"pressed\":false}\n"
                        "{\"type\":\"reset\"}\n") == 0);
    peer_ack(&p, paint.seq);
    CHECK(peer_paint(&p, &paint, 1000) == 1);
    CHECK(send_line(&c, "{\"type\":\"quit\"}\n") == 0);
    peer_ack(&p, paint.seq);
    CHECK(reap(&c, 5000) == 0);
    munmap((void *)p.region, p.size);
    close(p.fd);
out:
    cleanup_child(&c);
}

/* Send CODE's press and release. */
static void tap(struct child *c, const char *code)
{
    char lines[256];
    snprintf(lines, sizeof lines,
             "{\"type\":\"key\",\"code\":\"%s\",\"pressed\":true}\n"
             "{\"type\":\"key\",\"code\":\"%s\",\"pressed\":false}\n",
             code, code);
    CHECK(send_line(c, lines) == 0);
}

/* Paint and acknowledge for MS milliseconds. */
static void play(struct peer *p, int ms)
{
    struct shm_paint paint;
    long end = now_ms() + ms;
    while (now_ms() < end && peer_paint(p, &paint, 500) == 1)
        peer_ack(p, paint.seq);
}

/* DOOM-07: the game's own quit ends the process.  doomgeneric's I_Quit
 * runs the exit hooks and returns; after a normal game Doom's D_Endoom
 * hook happens to exit, but under -testcontrols it returns, so only our
 * hook can end the process.  There F10 calls I_Quit straight away, as the
 * menu's "Quit Game? y" does. */
static void test_doom_menu_quit(const char *program)
{
    char buf[512];
    const char *wad = find_wad(buf, sizeof buf);
    if (!wad)
        return;
    const char *args[] = { "-iwad", wad, "-testcontrols", NULL };
    struct child c;
    struct peer p;
    CHECK(spawn(&c, program, args) == 0);
    if (peer_connect(&p, &c) == 0) {
        play(&p, 1000);
        tap(&c, "F10");
        play(&p, 300);
        CHECK(reap(&c, 3000) == 0);
        munmap((void *)p.region, p.size);
        close(p.fd);
    }
    cleanup_child(&c);
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    test_framing_hash();
    test_header_golden();
    test_hello_golden();
    test_payloads();
    test_socketpair_roundtrip();
    test_keymap();
    test_input();
    test_control_parse();
    test_control_stream();
    test_clamp();
    test_scale();
    test_frames_in_process();
    char *program = argc > 1 ? realpath(argv[1], NULL) : NULL;
    if (program) {
        test_pattern_end_to_end(program);
        test_pattern_resize(program);
        test_pattern_resize_early(program);
        test_exit_paths(program);
        test_doom_end_to_end(program);
        test_doom_menu_quit(program);
        free(program);
    } else {
        printf("skipped: end-to-end (no program given, or not found)\n");
    }
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
