/* control.h: the NDJSON control channel on stdin.
 *
 * One flat JSON object per line:
 *   {"type":"key","code":"KeyW","pressed":true,"repeat":false}
 *   {"type":"mouse","dx":12.5,"dy":0,"buttons":1}   relative motion, buttons held
 *   {"type":"reset"}   release every key and mouse button
 *   {"type":"quit"}
 * Mouse buttons are Doom's bits: 0 fire, 1 strafe, 2 forward.
 * Unknown keys are ignored; anything else on a line makes it malformed. */
#ifndef ROMACS_DOOM_CONTROL_H
#define ROMACS_DOOM_CONTROL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CONTROL_MAX_LINE 1024
#define CONTROL_MAX_CODE 32
/* A mouse message's motion is bounded to this, either way, per axis. */
#define CONTROL_MAX_MOTION 1e6
#define CONTROL_MAX_BUTTONS 0xffu

enum control_type {
    CONTROL_KEY,
    CONTROL_MOUSE,
    CONTROL_RESET,
    CONTROL_QUIT,
};

struct control_msg {
    enum control_type type;
    char code[CONTROL_MAX_CODE];
    bool pressed;
    bool repeat;
    double dx, dy;     /* a mouse message's, within +-CONTROL_MAX_MOTION */
    uint32_t buttons;  /* at most CONTROL_MAX_BUTTONS */
};

/* Parse LINE of LEN bytes (no newline).  0, or -1 when malformed. */
int control_parse(const char *line, size_t len, struct control_msg *msg);

/* Splits a byte stream into lines of at most CONTROL_MAX_LINE bytes; a
 * longer line is dropped whole. */
struct control_reader {
    char buf[CONTROL_MAX_LINE];
    size_t len;
    bool overlong;
};

typedef void (*control_handler)(const struct control_msg *msg, void *data);

void control_reader_init(struct control_reader *reader);
/* Feed BYTES; HANDLER gets each well-formed message, in order.  Returns
 * the number of malformed or overlong lines met. */
int control_feed(struct control_reader *reader, const char *bytes, size_t len,
                 control_handler handler, void *data);

#endif
