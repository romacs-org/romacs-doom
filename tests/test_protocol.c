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

/* The tic's mouse events, as "BUTTONS:DX:DY" each, space-separated;
 * "" for none. */
static const char *tic(struct input *in)
{
    static char text[64];
    struct input_mouse m[INPUT_MOUSE_EVENTS];
    int n = input_take_mouse(in, m);
    size_t len = 0;
    text[0] = '\0';
    for (int i = 0; i < n; i++)
        len += (size_t)snprintf(text + len, sizeof text - len, "%s%d:%d:%d", i ? " " : "",
                                m[i].buttons, m[i].dx, m[i].dy);
    return text;
}

#define TIC(in, want) CHECK(strcmp(tic(in), want) == 0)

static void test_input_motion(void)
{
    struct input in;
    input_init(&in);
    TIC(&in, ""); /* nothing moved, nothing held */
    /* Motion adds up between tics, into one event. */
    input_mouse(&in, 3, 0, 0);
    input_mouse(&in, 4, -2, 0);
    TIC(&in, "0:7:-2");
    TIC(&in, "");
    /* Fractions carry over to the next tic, either way. */
    input_mouse(&in, 0.6, 0, 0);
    TIC(&in, "");
    input_mouse(&in, 0.6, 0, 0);
    TIC(&in, "0:1:0");
    input_mouse(&in, -1.5, 0, 0);
    TIC(&in, "0:-1:0");
    input_mouse(&in, -0.4, 0, 0); /* 0.2 left, then -0.2: nothing whole */
    TIC(&in, "");
    /* A flick past Doom's 16-bit turn is bounded, the excess dropped. */
    input_mouse(&in, 1e6, -1e6, 0);
    TIC(&in, "0:2048:-2048");
    TIC(&in, "");
    /* Held buttons ride along with motion. */
    input_mouse(&in, 0, 0, 1);
    TIC(&in, "1:0:0");
    input_mouse(&in, 5, 0, 1);
    TIC(&in, "1:5:0");
}

static void test_input_buttons(void)
{
    struct input in;
    input_init(&in);
    /* Pressed: the mask.  Any let go: all up first, which Doom's menu
     * passes to play, then what is still held. */
    const char *const want[] = { "1:0:0", "3:0:0", "0:0:0 2:0:0", "0:0:0" };
    const unsigned masks[] = { 1, 3, 2, 0 };
    for (int i = 0; i < 4; i++) {
        input_mouse(&in, 0, 0, masks[i]);
        TIC(&in, want[i]);
        TIC(&in, "");
    }
    /* DOOM-08: a change goes without motion, which waits a tic. */
    input_mouse(&in, 0, 0, 1);
    TIC(&in, "1:0:0");
    input_mouse(&in, 200, 0, 0);
    TIC(&in, "0:0:0");
    TIC(&in, "0:200:0");
    /* A click within one tic is down for that tic, up the next. */
    input_mouse(&in, 0, 0, 1);
    input_mouse(&in, 0, 0, 0);
    TIC(&in, "1:0:0");
    TIC(&in, "0:0:0");
    TIC(&in, "");
    /* DOOM-09: seen down, then let go, pressed, let go within a tic: up. */
    input_mouse(&in, 0, 0, 1);
    TIC(&in, "1:0:0");
    input_mouse(&in, 0, 0, 0);
    input_mouse(&in, 0, 0, 1);
    input_mouse(&in, 0, 0, 0);
    TIC(&in, "0:0:0");
    TIC(&in, "");
}

static void test_input_mouse_reset(void)
{
    struct input in;
    struct input_event e;
    input_init(&in);
    /* Reset lets keys and buttons go and drops motion. */
    input_mouse(&in, 0, 0, 5);
    input_key(&in, "KeyW", true, false);
    TIC(&in, "5:0:0");
    input_mouse(&in, 9.5, 0, 5);
    input_reset(&in);
    TIC(&in, "0:0:0");
    TIC(&in, "");
    CHECK(input_pop(&in, &e) && e.pressed && input_pop(&in, &e) && !e.pressed);
    /* ...telling Doom all are up even when it was told so before: what
     * Doom was told is not always what play saw. */
    input_reset(&in);
    TIC(&in, "0:0:0");
    /* DOOM-08: a press in the reset's tic comes after its all up. */
    input_mouse(&in, 0, 0, 2);
    TIC(&in, "2:0:0");
    input_reset(&in);
    input_mouse(&in, 0, 0, 2);
    TIC(&in, "0:0:0 2:0:0");
    TIC(&in, "");
    /* DOOM-10: a resync, as the menu closes, tells Doom again. */
    input_resync_mouse(&in);
    TIC(&in, "0:0:0 2:0:0");
    TIC(&in, "");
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

}

static void test_control_parse_mouse(void)
{
    struct control_msg m;
    /* Mouse: motion either way, whole or not; buttons a small mask. */
    CHECK(parse("{\"type\":\"mouse\",\"dx\":12,\"dy\":-3,\"buttons\":1}", &m) == 0);
    CHECK(m.type == CONTROL_MOUSE && m.dx == 12 && m.dy == -3 && m.buttons == 1);
    CHECK(parse("{\"buttons\":0,\"type\":\"mouse\",\"dx\":-0.75,\"dy\":1.5e1}", &m) == 0);
    CHECK(m.type == CONTROL_MOUSE && m.dx == -0.75 && m.dy == 15 && m.buttons == 0);
    CHECK(parse("{\"type\":\"mouse\",\"buttons\":255}", &m) == 0);
    CHECK(m.type == CONTROL_MOUSE && m.dx == 0 && m.dy == 0 && m.buttons == 255);
    /* Out-of-range motion is bounded, not refused. */
    CHECK(parse("{\"type\":\"mouse\",\"dx\":-1e300,\"dy\":1e9,\"buttons\":0}", &m) == 0);
    CHECK(m.dx == -CONTROL_MAX_MOTION && m.dy == CONTROL_MAX_MOTION);
    CHECK(parse("{\"type\":\"mouse\",\"dx\":1}", &m) < 0);                       /* no buttons */
    CHECK(parse("{\"type\":\"mouse\",\"dx\":1e999,\"buttons\":0}", &m) < 0);    /* not finite */
    CHECK(parse("{\"type\":\"mouse\",\"dx\":\"1\",\"buttons\":0}", &m) < 0);
    CHECK(parse("{\"type\":\"mouse\",\"dx\":null,\"buttons\":0}", &m) < 0);
    CHECK(parse("{\"type\":\"mouse\",\"dx\":1-2,\"buttons\":0}", &m) < 0);
    CHECK(parse("{\"type\":\"mouse\",\"dx\":-,\"buttons\":0}", &m) < 0);
    CHECK(parse("{\"type\":\"mouse\",\"dx\":1234567890123456789012345678901234,\"buttons\":0}", &m) < 0);
    CHECK(parse("{\"type\":\"mouse\",\"buttons\":-1}", &m) < 0);
    CHECK(parse("{\"type\":\"mouse\",\"buttons\":1.5}", &m) < 0);
    CHECK(parse("{\"type\":\"mouse\",\"buttons\":256}", &m) < 0);
    CHECK(parse("{\"type\":\"mouse\",\"buttons\":true}", &m) < 0);
    /* The old resize is no message now. */
    CHECK(parse("{\"type\":\"resize\",\"width\":1920,\"height\":1080}", &m) < 0);
}

struct seen {
    int keys, resets, quits, mice;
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
    s->mice += msg->type == CONTROL_MOUSE;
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
                         "{\"type\":\"mouse\",\"dx\":2.5,\"dy\":0,\"buttons\":1}\n"
                         "{\"type\":\"key\",\"code\":\"KeyS\",\"pre";
    int bad = control_feed(&r, stream, strlen(stream), on_msg, &s);
    CHECK(bad == 1 && s.keys == 1 && s.resets == 1 && s.mice == 1);
    bad = control_feed(&r, "ssed\":false}\n{\"type\":\"quit\"}\n", 30, on_msg, &s);
    CHECK(bad == 0 && s.keys == 2 && strcmp(s.last_code, "KeyS") == 0 && s.quits == 1);

    /* An overlong line is dropped whole; the next one still parses. */
    char big[CONTROL_MAX_LINE * 2 + 1];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\n';
    CHECK(control_feed(&r, big, sizeof big, on_msg, &s) == 1);
    CHECK(control_feed(&r, "{\"type\":\"reset\"}\n", 17, on_msg, &s) == 0 && s.resets == 2);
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

/* The producer in this process, against a peer on its socket: frames
 * are painted opaque, at their own size, in the one region; an equal
 * frame is not painted again. */
/* Connect a peer to F, listening on PATH, through the hello and the
 * region's map: the peer's socket, its decoder in *D. */
static int peer_in_process(struct frames *f, const char *path, struct decoder *d)
{
    uint8_t hello[64], body[256];
    int fd = connect_to(path);
    CHECK(fd >= 0 && frames_on_readable(f) == 0 && f->state == FRAMES_HANDSHAKE);
    size_t len = wire_hello_encode((uint32_t)getpid(), hello, sizeof hello);
    CHECK(channel_send_record(fd, 0, CLASS_HELLO, KIND_HELLO, hello, (uint32_t)len, -1) == 0);
    CHECK(frames_on_readable(f) == 0 && f->state == FRAMES_READY);
    decoder_init(d);
    struct wire_header h;
    CHECK(read_record(fd, d, &h, body, sizeof body, NULL, NULL, 1000) == 1 && h.class_id == CLASS_HELLO);
    int region_fd = -1;
    struct region_map map;
    CHECK(expect_record(fd, d, KIND_REGION_MAP, body, &region_fd));
    CHECK(wire_region_map_decode(body, REGION_MAP_LEN, &map) == 0 && map.region_id == 1 && map.size == 2 * SLOT);
    if (region_fd >= 0)
        close(region_fd);
    return fd;
}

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
    struct decoder d;
    int fd = peer_in_process(&f, path, &d);
    uint8_t body[256], ack[ACK_LEN];
    struct wire_header h;
    struct shm_paint paint;
    CHECK(expect_record(fd, &d, KIND_SHM_PAINT, body, NULL));
    CHECK(wire_shm_paint_decode(body, SHM_PAINT_LEN, &paint) == 0 && paint.seq == 1 && paint.region_id == 1);
    wire_ack_encode(&(struct ack){ 1, 1 }, ack);
    CHECK(channel_send_record(fd, 1, CLASS_SURFACE_FRAMES, KIND_ACK, ack, sizeof ack, -1) == 0);
    CHECK(frames_on_readable(&f) == 0 && !f.in_flight);
    /* The same frame again: nothing to paint. */
    frames_present(&f, a);
    CHECK(read_record(fd, &d, &h, body, sizeof body, NULL, NULL, 50) == 0);
    /* Another: painted in the other slot, as is, opaque. */
    frames_present(&f, b);
    CHECK(expect_record(fd, &d, KIND_SHM_PAINT, body, NULL));
    CHECK(wire_shm_paint_decode(body, SHM_PAINT_LEN, &paint) == 0 && paint.seq == 2);
    CHECK(paint.width == WIDTH && paint.height == HEIGHT && paint.stride == WIDTH * 4);
    CHECK(paint.format == FORMAT_BGRA8_SRGB && paint.offset == SLOT);
    const uint32_t *px = (const uint32_t *)(f.region.map + paint.offset);
    int same = 1;
    for (uint32_t i = 0; i < WIDTH * HEIGHT; i++)
        same &= px[i] == (b[i] | FRAMES_OPAQUE);
    CHECK(same);
    /* Closing unmaps the region. */
    frames_close(&f);
    CHECK(expect_record(fd, &d, KIND_REGION_UNMAP, body, NULL) && wire_get_u64(body) == 1);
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

/* Connect P to C: one region, 1, for two 640x400 frames. */
static int peer_connect(struct peer *p, struct child *c)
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
    CHECK(wire_region_map_decode(body, h.len, &map) == 0 && map.region_id == 1
          && map.size == 2 * SLOT);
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

static void check_paint(const struct peer *p, const struct shm_paint *paint, uint64_t seq)
{
    CHECK(paint->producer == 1 && paint->seq == seq && paint->region_id == 1);
    CHECK(paint->width == WIDTH && paint->height == HEIGHT && paint->stride == WIDTH * 4);
    CHECK(paint->format == FORMAT_BGRA8_SRGB);
    CHECK(paint->offset == 0 || paint->offset == SLOT);
    CHECK(paint->offset + (uint64_t)paint->stride * paint->height <= p->size);
    int opaque = 1;
    for (uint32_t y = 0; y < HEIGHT; y += 37)
        for (uint32_t x = 0; x < WIDTH; x += 41)
            opaque &= (pixel(p, paint, x, y) >> 24) == 0xff;
    CHECK(opaque);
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

    /* Stdout stays open while the game lives (a closed one polls as
     * readable forever and makes GNU Emacs spin).  Any extra output is
     * only periodic stats lines, never EOF. */
    struct pollfd out = { c.out, POLLIN, 0 };
    CHECK(poll(&out, 1, 50) >= 0 && !(out.revents & POLLHUP));

    /* Stdin's end ends the program, cleanly. */
    close(c.in);
    c.in = -1;
    CHECK(reap(&c, 3000) == 0);
    char extra[256];
    read_out(&c, extra, sizeof extra, 100, 0);
    CHECK(extra[0] == '\0' || strstr(extra, "\"type\":\"stats\"") != NULL);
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


/* Mouse motion moves the pattern's square; a resize line is malformed
 * and changes nothing: the frames stay 640x400 in region 1. */
static void test_pattern_mouse(const char *program)
{
    static const char *const args[] = { "--test-pattern", NULL };
    struct child c;
    struct peer p;
    CHECK(spawn(&c, program, args) == 0);
    if (peer_connect(&p, &c) < 0)
        goto out;
    struct shm_paint last;
    CHECK(peer_paint(&p, &last, 2000) == 1);
    uint32_t cx = (WIDTH - 32) / 2 + 2, cy = (HEIGHT - 32) / 2 + 2;
    CHECK((pixel(&p, &last, cx, cy) & 0xffffffu) == 0xffffffu);
    /* 100 to the right, as halves: fractions add up. */
    for (int i = 0; i < 200; i++)
        CHECK(send_line(&c, "{\"type\":\"mouse\",\"dx\":0.5,\"dy\":0,\"buttons\":0}\n") == 0);
    CHECK(send_line(&c, "{\"type\":\"resize\",\"width\":1000,\"height\":400}\n") == 0);
    long end = now_ms() + 300;
    while (now_ms() < end) {
        peer_ack(&p, last.seq);
        if (peer_paint(&p, &last, 500) != 1)
            break;
    }
    check_paint(&p, &last, last.seq);
    CHECK((pixel(&p, &last, cx, cy) & 0xffffffu) != 0xffffffu);
    CHECK((pixel(&p, &last, cx + 100, cy) & 0xffffffu) == 0xffffffu);
    CHECK((pixel(&p, &last, cx + 100 + 29, cy + 29) & 0xffffffu) == 0xffffffu);
    CHECK((pixel(&p, &last, cx + 100 + 31, cy) & 0xffffffu) != 0xffffffu);
    CHECK(p.seq_ok);
    close(c.in);
    c.in = -1;
    CHECK(reap(&c, 3000) == 0);
    munmap((void *)p.region, p.size);
    close(p.fd);
out:
    cleanup_child(&c);
}

/* After one second of live painting, stdout emits a stats line with fps. */
static void test_pattern_fps_stats(const char *program)
{
    static const char *const args[] = { "--test-pattern", NULL };
    struct child c;
    struct peer p;
    CHECK(spawn(&c, program, args) == 0);
    if (peer_connect(&p, &c) < 0)
        goto out;
    struct shm_paint last;
    CHECK(peer_paint(&p, &last, 2000) == 1);
    long end = now_ms() + 1250;
    while (now_ms() < end) {
        peer_ack(&p, last.seq);
        if (peer_paint(&p, &last, 500) != 1)
            break;
    }
    char line[256];
    CHECK(read_out(&c, line, sizeof line, 500, 1) > 0);
    unsigned fps = 0;
    CHECK(sscanf(line, "{\"type\":\"stats\",\"fps\":%u}", &fps) == 1 && fps >= 15);
    close(c.in);
    c.in = -1;
    CHECK(reap(&c, 3000) == 0);
    munmap((void *)p.region, p.size);
    close(p.fd);
out:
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

/* Real Doom in E1M1, driven like Romacs: its peer, the last paint, and
 * a frame to compare with.  The 3D view is the top VIEW_H rows; the
 * status bar's ammo count is at its left. */
enum { VIEW_H = 336, AMMO_X1 = 100, AMMO_Y0 = 340, AMMO_Y1 = 380 };
#define VIEW_SAMPLES ((int)((WIDTH / 3 + 1) * (VIEW_H / 3)))

struct level {
    struct child c;
    struct peer p;
    struct shm_paint last;
    uint32_t *before;
};

/* Paint and acknowledge for MS milliseconds. */
static void level_play(struct level *l, int ms)
{
    long end = now_ms() + ms;
    while (now_ms() < end && peer_paint(&l->p, &l->last, 500) == 1)
        peer_ack(&l->p, l->last.seq);
}

/* Start Doom in E1M1, recording the demo DEMO.lmp unless DEMO is NULL,
 * and play past the level's start.  0, or -1 with nothing to free but
 * level_end's. */
static int level_start(struct level *l, const char *program, const char *wad, const char *demo)
{
    const char *args[] = { "-iwad", wad, "-warp", "1", "1", "-longtics", "-record", demo, NULL };
    if (!demo)
        args[5] = NULL;
    memset(l, 0, sizeof *l);
    l->before = malloc(SLOT);
    CHECK(spawn(&l->c, program, args) == 0);
    if (!l->before || peer_connect(&l->p, &l->c) < 0)
        return -1;
    level_play(l, 1500);
    return 0;
}

static void level_end(struct level *l, bool connected)
{
    if (connected) {
        CHECK(send_line(&l->c, "{\"type\":\"quit\"}\n") == 0);
        peer_ack(&l->p, l->last.seq);
        CHECK(reap(&l->c, 5000) == 0);
        munmap((void *)l->p.region, l->p.size);
        close(l->p.fd);
    }
    free(l->before);
    cleanup_child(&l->c);
}

/* Keep the last paint to compare with. */
static void level_shot(struct level *l)
{
    for (uint32_t y = 0; y < HEIGHT; y++)
        for (uint32_t x = 0; x < WIDTH; x++)
            l->before[y * WIDTH + x] = pixel(&l->p, &l->last, x, y);
}

/* How many of X0..X1 x Y0..Y1's pixels, every third, changed since the
 * shot. */
static int level_changed(const struct level *l, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
    int n = 0;
    for (uint32_t y = y0; y < y1; y += 3)
        for (uint32_t x = x0; x < x1; x += 3)
            n += pixel(&l->p, &l->last, x, y) != l->before[y * WIDTH + x];
    return n;
}

static int view_changed(const struct level *l)
{
    return level_changed(l, 0, WIDTH, 0, VIEW_H);
}

static int ammo_changed(const struct level *l)
{
    return level_changed(l, 0, AMMO_X1, AMMO_Y0, AMMO_Y1);
}

/* Whether the ammo count changes while MS milliseconds are played. */
static bool firing_for(struct level *l, int ms)
{
    level_shot(l);
    level_play(l, ms);
    return ammo_changed(l) > 0;
}

static void level_send(struct level *l, const char *lines)
{
    CHECK(send_line(&l->c, lines) == 0);
}

#define MOUSE(dx, buttons) "{\"type\":\"mouse\",\"dx\":" #dx ",\"dy\":0,\"buttons\":" #buttons "}\n"
#define KEY(code, pressed) "{\"type\":\"key\",\"code\":\"" code "\",\"pressed\":" pressed "}\n"
#define TAP(code) KEY(code, "true") KEY(code, "false")

/* The mouse in E1M1: motion turns the view, a click fires the pistol.
 * Both are measured against the same span left idle, as the status
 * bar's face and E1M1's lights change frames unprompted. */
static void test_doom_mouse(const char *program, const char *wad)
{
    struct level l;
    bool up = level_start(&l, program, wad, NULL) == 0;
    if (up) {
        level_shot(&l);
        level_play(&l, 600);
        int idle_view = view_changed(&l), idle_ammo = ammo_changed(&l);
        /* About 90 degrees to the right: 2000 units, at 8/65536 of a turn each. */
        level_shot(&l);
        for (int i = 0; i < 40; i++)
            level_send(&l, MOUSE(50, 0));
        level_play(&l, 600);
        int turned = view_changed(&l), turn_ammo = ammo_changed(&l);
        /* A click, pressed and released within one tic, fires once. */
        level_shot(&l);
        level_send(&l, MOUSE(0, 1) MOUSE(0, 0));
        level_play(&l, 800);
        int fired_ammo = ammo_changed(&l);
        printf("real Doom mouse: view changed idle %d, turned %d of %d; ammo changed idle %d, "
               "turning %d, firing %d\n",
               idle_view, turned, VIEW_SAMPLES, idle_ammo, turn_ammo, fired_ammo);
        /* Measured: idle about 8% (E1M1's lights flicker), turned about 85%. */
        CHECK(idle_view < VIEW_SAMPLES / 6);
        CHECK(turned > VIEW_SAMPLES / 2 && turned > 5 * idle_view);
        CHECK(idle_ammo == 0 && turn_ammo == 0);
        CHECK(fired_ammo > 20);
        /* Held fire, then a reset: Doom sees the button up, and stops. */
        level_send(&l, MOUSE(0, 1));
        CHECK(firing_for(&l, 600));
        level_send(&l, "{\"type\":\"reset\"}\n");
        level_play(&l, 1200);
        CHECK(!firing_for(&l, 800));
    }
    level_end(&l, up);
}

#define RESET "{\"type\":\"reset\"}\n"

/* Fire must have stopped: say which CASE when it has not. */
static void check_stopped(struct level *l, const char *name)
{
    level_play(l, 1200); /* the last shot's animation ends */
    bool still = firing_for(l, 1000);
    if (still)
        fprintf(stderr, "  fire stuck: %s\n", name);
    CHECK(!still);
    level_send(l, RESET MOUSE(0, 0));
    level_play(l, 1200);
}

/* HOLD (fire among it), the menu opened, IN_MENU sent, the menu closed,
 * AFTER sent: fire must stop.  Doom's open menu takes a mouse event that
 * moves it or has fire or strafe down as a menu key, so play never sees
 * it. */
static void menu_case(struct level *l, const char *name, const char *hold, const char *in_menu,
                      const char *after)
{
    level_send(l, hold);
    CHECK(firing_for(l, 600));
    level_send(l, TAP("Escape"));
    level_play(l, 300);
    level_send(l, in_menu);
    level_play(l, 300);
    level_send(l, TAP("Escape"));
    level_send(l, after);
    check_stopped(l, name);
}

/* DOOM-08: fire let go in the menu while moving sideways, then with a
 * reset after; fire let go while strafe stays held, its event Back to
 * the menu. */
static void test_doom_menu_release(const char *program, const char *wad)
{
    struct level l;
    bool up = level_start(&l, program, wad, NULL) == 0;
    if (up) {
        menu_case(&l, "release moving", MOUSE(0, 1), MOUSE(200, 0), "");
        menu_case(&l, "release moving, reset", MOUSE(0, 1), MOUSE(200, 0), RESET);
        menu_case(&l, "release, strafe held", MOUSE(0, 3), MOUSE(0, 2), "");
    }
    level_end(&l, up);
}

/* DOOM-09: fire seen down, then let go, pressed and let go again, all
 * within one tic.  DOOM-08: in the menu, a reset and a press of strafe
 * within one tic: play must see the reset's all up first. */
static void test_doom_button_edges(const char *program, const char *wad)
{
    struct level l;
    bool up = level_start(&l, program, wad, NULL) == 0;
    if (up) {
        level_send(&l, MOUSE(0, 1));
        CHECK(firing_for(&l, 600));
        level_send(&l, MOUSE(0, 0) MOUSE(0, 1) MOUSE(0, 0));
        check_stopped(&l, "let go, pressed, let go in a tic");
        menu_case(&l, "reset and strafe in a tic", MOUSE(0, 1), RESET MOUSE(0, 2), "");
    }
    level_end(&l, up);
}

/* Of the demo NAME.lmp in DIR, recorded with -longtics (a 13-byte
 * header, then forward, side, turn as two bytes, buttons a tic, then
 * 0x80), the tics that turned and those that strafed. */
static void demo_moves(const char *dir, const char *name, int *turned, int *strafed)
{
    char path[160];
    uint8_t demo[1 << 16];
    snprintf(path, sizeof path, "%s/%s.lmp", dir, name);
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(demo, 1, sizeof demo, f) : 0;
    if (f)
        fclose(f);
    CHECK(n > 13 && demo[n - 1] == 0x80);
    *turned = *strafed = 0;
    for (size_t at = 13; at + 5 <= n; at += 5) {
        *turned += demo[at + 2] != 0 || demo[at + 3] != 0;
        *strafed += demo[at + 1] != 0;
    }
}

/* DOOM-10: fire and strafe held, the menu opened, fire let go, the menu
 * closed, the Left Arrow held.  The open menu took the event with strafe
 * still down, so play must hear of it again as the menu closes: fire
 * stops, and the arrow strafes, never turns.  Doom's demo of the game
 * tells which, tic by tic; it is written as Doom quits, which ends in
 * I_Error's "Demo recorded". */
static void test_doom_strafe_after_menu(const char *program, const char *wad)
{
    struct level l;
    bool up = level_start(&l, program, wad, "strafe") == 0;
    if (up) {
        level_send(&l, MOUSE(0, 3));
        CHECK(firing_for(&l, 600));
        level_send(&l, TAP("Escape"));
        level_play(&l, 300);
        level_send(&l, MOUSE(0, 2));
        level_play(&l, 300);
        level_send(&l, TAP("Escape"));
        level_play(&l, 1200);
        CHECK(!firing_for(&l, 1000));
        level_send(&l, KEY("ArrowLeft", "true"));
        level_play(&l, 300);
        level_send(&l, KEY("ArrowLeft", "false") MOUSE(0, 0) "{\"type\":\"quit\"}\n");
        level_play(&l, 300);
        CHECK(reap(&l.c, 5000) >= 0);
        int turned, strafed;
        demo_moves(l.c.dir, "strafe", &turned, &strafed);
        printf("real Doom arrow after the menu: %d tics turned, %d strafed\n", turned, strafed);
        CHECK(turned == 0 && strafed > 0);
        munmap((void *)l.p.region, l.p.size);
        close(l.p.fd);
    }
    level_end(&l, false);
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
    test_input_motion();
    test_input_buttons();
    test_input_mouse_reset();
    test_control_parse();
    test_control_parse_mouse();
    test_control_stream();
    test_frames_in_process();
    char *program = argc > 1 ? realpath(argv[1], NULL) : NULL;
    if (program) {
        test_pattern_end_to_end(program);
        test_pattern_mouse(program);
        test_pattern_fps_stats(program);
        test_exit_paths(program);
        test_doom_end_to_end(program);
        char buf[512];
        const char *wad = find_wad(buf, sizeof buf);
        if (wad) {
            test_doom_mouse(program, wad);
            test_doom_menu_release(program, wad);
            test_doom_button_edges(program, wad);
            test_doom_strafe_after_menu(program, wad);
        }
        test_doom_menu_quit(program);
        free(program);
    } else {
        printf("skipped: end-to-end (no program given, or not found)\n");
    }
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
