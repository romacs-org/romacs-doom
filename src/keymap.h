/* keymap.h: W3C KeyboardEvent.code strings to Doom keys.
 *
 * Each code maps to the key Doom acts on (data1 of its event) and the
 * character it types (data2), which cheats, savegame names and y/n prompts
 * read.  So KeyF fires and still types the f of "idkfa". */
#ifndef ROMACS_DOOM_KEYMAP_H
#define ROMACS_DOOM_KEYMAP_H

#include <stdint.h>

struct keymap_entry {
    const char *code;
    uint8_t key;   /* the Doom key (doomkeys.h) */
    uint8_t typed; /* the character typed, or 0 */
};

/* At most this many codes are mapped. */
#define KEYMAP_MAX 128

extern const struct keymap_entry keymap_table[];
extern const int keymap_size;

/* The index of CODE in keymap_table, or -1 for a code Doom has no use for. */
int keymap_lookup(const char *code);

#endif
