/* keymap.c: W3C KeyboardEvent.code strings to Doom keys. */
#include "keymap.h"

#include <string.h>

#include "doomkeys.h"

#define LETTER(upper, lower) { "Key" #upper, lower, lower }
#define DIGIT(n) { "Digit" #n, '0' + n, '0' + n }

const struct keymap_entry keymap_table[] = {
    /* Movement */
    { "ArrowUp", KEY_UPARROW, 0 },
    { "ArrowDown", KEY_DOWNARROW, 0 },
    { "ArrowLeft", KEY_LEFTARROW, 0 },
    { "ArrowRight", KEY_RIGHTARROW, 0 },
    { "KeyW", KEY_UPARROW, 'w' },
    { "KeyS", KEY_DOWNARROW, 's' },
    { "KeyA", KEY_STRAFE_L, 'a' },
    { "KeyD", KEY_STRAFE_R, 'd' },
    /* Actions */
    { "ControlLeft", KEY_FIRE, 0 },
    { "ControlRight", KEY_FIRE, 0 },
    { "KeyF", KEY_FIRE, 'f' },
    { "Space", KEY_USE, ' ' },
    { "KeyE", KEY_USE, 'e' },
    { "ShiftLeft", KEY_RSHIFT, 0 },
    { "ShiftRight", KEY_RSHIFT, 0 },
    { "AltLeft", KEY_LALT, 0 },
    { "AltRight", KEY_LALT, 0 },
    /* Menus and weapons */
    { "Enter", KEY_ENTER, KEY_ENTER },
    { "NumpadEnter", KEY_ENTER, KEY_ENTER },
    { "Escape", KEY_ESCAPE, KEY_ESCAPE },
    { "Tab", KEY_TAB, KEY_TAB },
    { "Backspace", KEY_BACKSPACE, KEY_BACKSPACE },
    { "Pause", KEY_PAUSE, 0 },
    { "Minus", KEY_MINUS, '-' },
    { "Equal", KEY_EQUALS, '=' },
    DIGIT(0), DIGIT(1), DIGIT(2), DIGIT(3), DIGIT(4),
    DIGIT(5), DIGIT(6), DIGIT(7), DIGIT(8), DIGIT(9),
    { "F1", KEY_F1, 0 }, { "F2", KEY_F2, 0 }, { "F3", KEY_F3, 0 },
    { "F4", KEY_F4, 0 }, { "F5", KEY_F5, 0 }, { "F6", KEY_F6, 0 },
    { "F7", KEY_F7, 0 }, { "F8", KEY_F8, 0 }, { "F9", KEY_F9, 0 },
    { "F10", KEY_F10, 0 }, { "F11", KEY_F11, 0 }, { "F12", KEY_F12, 0 },
    /* The other letters type themselves: cheats, y/n, savegame names. */
    LETTER(B, 'b'), LETTER(C, 'c'), LETTER(G, 'g'), LETTER(H, 'h'),
    LETTER(I, 'i'), LETTER(J, 'j'), LETTER(K, 'k'), LETTER(L, 'l'),
    LETTER(M, 'm'), LETTER(N, 'n'), LETTER(O, 'o'), LETTER(P, 'p'),
    LETTER(Q, 'q'), LETTER(R, 'r'), LETTER(T, 't'), LETTER(U, 'u'),
    LETTER(V, 'v'), LETTER(X, 'x'), LETTER(Y, 'y'), LETTER(Z, 'z'),
};

_Static_assert(sizeof keymap_table / sizeof keymap_table[0] <= KEYMAP_MAX, "KEYMAP_MAX bounds the table");

const int keymap_size = (int)(sizeof keymap_table / sizeof keymap_table[0]);

int keymap_lookup(const char *code)
{
    for (int i = 0; i < keymap_size; i++)
        if (strcmp(keymap_table[i].code, code) == 0)
            return i;
    return -1;
}
