/* input.h: key edges and mouse motion from Romacs as Doom events.
 *
 * Tracks which codes are held, that is posted down and not yet up, so a
 * reset (focus lost) releases exactly those, and two codes on one Doom
 * key (both Shifts) release it only when the last of them goes up.  The
 * queue always has room for those releases: a down edge that would take
 * it is dropped instead, so Doom never keeps a key down that is not held
 * here.
 *
 * Mouse motion and buttons are state, not a queue: Doom takes one mouse
 * event a tic (a second would overwrite the first's motion), so motion
 * adds up between tics and buttons are the mask held.  A button pressed
 * and released within one tic is still seen down for that tic. */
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

/* The mouse event of one tic: Doom's ev_mouse data1..data3. */
struct input_mouse {
    int buttons;
    int dx, dy;
};

/* One tic's motion is bounded to this, per axis: Doom turns by a 16-bit
 * angle, and a larger turn would wrap the other way; the excess is
 * dropped. */
#define INPUT_MAX_MOTION 2048
#define INPUT_MOUSE_EVENTS 2

struct input {
    bool held[KEYMAP_MAX];
    unsigned held_count;
    struct input_event queue[INPUT_QUEUE];
    unsigned head, count;

    double mouse_dx, mouse_dy;  /* motion not yet taken, fractions kept */
    unsigned buttons;           /* the mask held */
    unsigned clicked;           /* buttons pressed since the last take */
    unsigned buttons_posted;    /* the mask Doom last saw */
    bool must_post;             /* post the buttons, even unchanged: a reset, a resync */
};

void input_init(struct input *input);
/* An edge of CODE.  A repeat of a held key posts another key-down (menus
 * repeat); a repeat of a key not held is dropped.  Returns -1 for a code
 * Doom ignores. */
int input_key(struct input *input, const char *code, bool pressed, bool repeat);
/* Mouse motion DX, DY since the last message, with BUTTONS held now. */
void input_mouse(struct input *input, double dx, double dy, unsigned buttons);
/* Release every held key and mouse button: Doom is told all are up,
 * whatever it was told before. */
void input_reset(struct input *input);
/* The oldest queued event: true with *EVENT set, false when empty. */
bool input_pop(struct input *input, struct input_event *event);
/* Up to MAX of the oldest events into OUT, oldest first; the rest stay
 * queued.  Returns how many. */
int input_take(struct input *input, struct input_event *out, int max);
/* Tell Doom the buttons held again, as after a reset but holding them. */
void input_resync_mouse(struct input *input);
/* This tic's mouse events, at most INPUT_MOUSE_EVENTS, into OUT: none
 * when Doom need not hear of the mouse, one of motion, or, when the
 * buttons changed, all up first if any went up (or a reset asks it),
 * then the mask held.  A change of buttons goes without motion, its
 * motion left for the next tic.  How many. */
int input_take_mouse(struct input *input, struct input_mouse *out);

#endif
