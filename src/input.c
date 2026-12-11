/* input.c: key edges and mouse motion from Romacs as Doom events. */
#include "input.h"

#include <math.h>
#include <string.h>

#include "keymap.h"

void input_init(struct input *input)
{
    memset(input, 0, sizeof *input);
}

/* Room is kept for the release of every held key, so a release always
 * fits: count + held_count <= INPUT_QUEUE throughout.  A down edge goes
 * only while that stays true after it. */
static bool room_for_down(const struct input *input)
{
    return input->count + input->held_count + 2 <= INPUT_QUEUE;
}

static void post(struct input *input, bool pressed, const struct keymap_entry *entry)
{
    struct input_event *event = &input->queue[(input->head + input->count) % INPUT_QUEUE];
    event->pressed = pressed;
    event->key = entry->key;
    event->typed = pressed ? entry->typed : 0;
    input->count++;
}

static bool key_held_elsewhere(const struct input *input, int index)
{
    for (int i = 0; i < keymap_size; i++)
        if (i != index && input->held[i] && keymap_table[i].key == keymap_table[index].key)
            return true;
    return false;
}

static void release(struct input *input, int index)
{
    input->held[index] = false;
    input->held_count--;
    if (!key_held_elsewhere(input, index))
        post(input, false, &keymap_table[index]);
}

int input_key(struct input *input, const char *code, bool pressed, bool repeat)
{
    int index = keymap_lookup(code);
    if (index < 0)
        return -1;
    if (!pressed) {
        if (input->held[index])
            release(input, index);
        return 0;
    }
    /* A repeat of a key not held belongs to a press a reset already
     * released: Doom must not see it go down again without a press. */
    if (repeat && !input->held[index])
        return 0;
    if (!room_for_down(input))
        return 0;
    if (!input->held[index]) {
        input->held[index] = true;
        input->held_count++;
    }
    post(input, true, &keymap_table[index]);
    return 0;
}

void input_mouse(struct input *input, double dx, double dy, unsigned buttons)
{
    input->mouse_dx += dx;
    input->mouse_dy += dy;
    input->clicked |= buttons & ~input->buttons;
    input->buttons = buttons;
}

void input_reset(struct input *input)
{
    for (int i = 0; i < keymap_size; i++)
        if (input->held[i])
            release(input, i);
    input->mouse_dx = input->mouse_dy = 0;
    input->buttons = input->clicked = 0;
    input->must_post = true;
}

/* The whole part of *MOTION, within INPUT_MAX_MOTION; the fraction stays
 * for the next tic, and what is past the bound is dropped. */
static int take_motion(double *motion)
{
    double whole = trunc(*motion);
    *motion -= whole;
    return (int)fmax(-INPUT_MAX_MOTION, fmin(INPUT_MAX_MOTION, whole));
}

/* The tic's button events into OUT: all up first when a button went up
 * or a reset asks it, as Doom's open menu passes that on to play but
 * takes an event with fire or strafe down as a menu key; then the mask
 * held, if any.  Their motion waits a tic, as the menu takes a moving
 * event too.  How many. */
static int take_buttons(struct input *input, unsigned buttons, struct input_mouse *out)
{
    int n = 0;
    if (input->must_post || (input->buttons_posted & ~buttons) != 0)
        out[n++] = (struct input_mouse){ .buttons = 0 };
    if (buttons != 0)
        out[n++] = (struct input_mouse){ .buttons = (int)buttons };
    input->must_post = false;
    input->buttons_posted = buttons;
    return n;
}

void input_resync_mouse(struct input *input)
{
    input->must_post = true;
}

int input_take_mouse(struct input *input, struct input_mouse *out)
{
    /* A press Doom saw down already, let go and pressed again within the
     * tic, is no new click. */
    unsigned buttons = input->buttons | (input->clicked & ~input->buttons_posted);
    input->clicked = 0;
    if (input->must_post || buttons != input->buttons_posted)
        return take_buttons(input, buttons, out);
    out->dx = take_motion(&input->mouse_dx);
    out->dy = take_motion(&input->mouse_dy);
    out->buttons = (int)buttons;
    return out->dx != 0 || out->dy != 0;
}

bool input_pop(struct input *input, struct input_event *event)
{
    if (input->count == 0)
        return false;
    *event = input->queue[input->head];
    input->head = (input->head + 1) % INPUT_QUEUE;
    input->count--;
    return true;
}

int input_take(struct input *input, struct input_event *out, int max)
{
    int taken = 0;
    while (taken < max && input_pop(input, &out[taken]))
        taken++;
    return taken;
}
