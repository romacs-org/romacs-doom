/* input.h: key edges from Romacs as Doom key events.
 *
 * Tracks which codes are held, that is posted down and not yet up, so a
 * reset (focus lost) releases exactly those, and two codes on one Doom
 * key (both Shifts) release it only when the last of them goes up.  The
 * queue always has room for those releases: a down edge that would take
 * it is dropped instead, so Doom never keeps a key down that is not held
 * here. */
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
    unsigned held_count;
    struct input_event queue[INPUT_QUEUE];
    unsigned head, count;
};

void input_init(struct input *input);
/* An edge of CODE.  A repeat of a held key posts another key-down (menus
 * repeat); a repeat of a key not held is dropped.  Returns -1 for a code
 * Doom ignores. */
int input_key(struct input *input, const char *code, bool pressed, bool repeat);
/* Release every held key. */
void input_reset(struct input *input);
/* The oldest queued event: true with *EVENT set, false when empty. */
bool input_pop(struct input *input, struct input_event *event);
/* Up to MAX of the oldest events into OUT, oldest first; the rest stay
 * queued.  Returns how many. */
int input_take(struct input *input, struct input_event *out, int max);

#endif
