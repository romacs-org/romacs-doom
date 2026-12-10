/* input.c: key edges from Romacs as Doom key events. */
#include "input.h"

#include <string.h>

#include "keymap.h"

void input_init(struct input *input)
{
    memset(input, 0, sizeof *input);
}

static void post(struct input *input, bool pressed, const struct keymap_entry *entry)
{
    if (input->count == INPUT_QUEUE) {
        /* Full: drop the oldest edge rather than the newest. */
        input->head = (input->head + 1) % INPUT_QUEUE;
        input->count--;
    }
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
    if (!key_held_elsewhere(input, index))
        post(input, false, &keymap_table[index]);
}

int input_key(struct input *input, const char *code, bool pressed, bool repeat)
{
    int index = keymap_lookup(code);
    if (index < 0)
        return -1;
    if (pressed) {
        if (!repeat)
            input->held[index] = true;
        post(input, true, &keymap_table[index]);
    } else if (input->held[index]) {
        release(input, index);
    }
    return 0;
}

void input_reset(struct input *input)
{
    for (int i = 0; i < keymap_size; i++)
        if (input->held[i])
            release(input, i);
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
