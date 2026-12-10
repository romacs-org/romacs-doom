/* input.h: key edges from Romacs as Doom key events.
 *
 * Tracks which codes are held, so a reset (focus lost) releases exactly
 * those, and two codes on one Doom key (both Shifts) release it only when
 * the last of them goes up. */
#ifndef ROMACS_DOOM_INPUT_H
#define ROMACS_DOOM_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#include "keymap.h"

#define INPUT_QUEUE 256

struct input_event {
    bool pressed;
    uint8_t key;
    uint8_t typed;
};

struct input {
    bool held[KEYMAP_MAX];
    struct input_event queue[INPUT_QUEUE];
    unsigned head, count;
};

void input_init(struct input *input);
/* An edge of CODE.  A repeat press posts another key-down (menus repeat),
 * without changing what is held.  Returns -1 for a code Doom ignores. */
int input_key(struct input *input, const char *code, bool pressed, bool repeat);
/* Release every held key. */
void input_reset(struct input *input);
/* The oldest queued event: true with *EVENT set, false when empty. */
bool input_pop(struct input *input, struct input_event *event);

#endif
