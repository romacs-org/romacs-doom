/* doom_backend.c: doomgeneric's platform layer, over the session.
 *
 * Implements the DG_* hooks and replaces doomgeneric's i_input.c: its
 * single-byte DG_GetKey cannot carry both the key Doom acts on and the
 * character it types, which cheats and savegame names read. */
#include <stdint.h>
#include <stdlib.h>

#include "doomgeneric.h"
#include "d_event.h"
#include "doomstat.h"
#include "i_system.h"

#include "doom_backend.h"
#include "session.h"

/* Typed characters come from the key's own table entry (data2), not from
 * the vanilla emulation of a bug. */
int vanilla_keyboard_mapping = 0;

/* Last of Doom's exit functions (I_AtExit runs them newest first), so
 * the game's own quit, F10 then y, ends the process: doomgeneric's I_Quit
 * runs the exit functions and returns. */
static void exit_after_quit(void)
{
    exit(0);
}

void DG_Init(void)
{
    I_AtExit(exit_after_quit, false);
}

void DG_DrawFrame(void)
{
    session_present(DG_ScreenBuffer);
    session_pump(0);
}

void DG_SleepMs(uint32_t ms)
{
    session_pump((int)ms);
}

uint32_t DG_GetTicksMs(void)
{
    return session_ticks_ms();
}

void DG_SetWindowTitle(const char *title)
{
    (void)title;
}

void I_InitInput(void)
{
}

/* Doom's event ring (d_event.c) holds MAXEVENTS - 1 events and overwrites
 * on overflow.  Doom empties it right after each I_GetEvent (BuildNewTic:
 * I_StartTic, then ProcessEvents), so a call posts at most that many,
 * room kept for the tic's mouse events; the rest wait in our queue for
 * the next tic.
 *
 * G_Responder takes ev_mouse whatever usemouse says (only the
 * -testcontrols speed box reads it), its motion times
 * (mouse_sensitivity + 5) / 10: data2 turns, data3 walks. */
#define DOOM_EVENT_ROOM (64 - 1)

/* Whether the menu was open at the last I_GetEvent. */
static boolean menu_was_open;

void I_GetEvent(void)
{
    struct input_event edges[DOOM_EVENT_ROOM - INPUT_MOUSE_EVENTS];
    struct input_mouse mice[INPUT_MOUSE_EVENTS];
    session_pump(0);
    int count = input_take(&session.input, edges, DOOM_EVENT_ROOM - INPUT_MOUSE_EVENTS);
    for (int i = 0; i < count; i++) {
        event_t event = {
            .type = edges[i].pressed ? ev_keydown : ev_keyup,
            .data1 = edges[i].key,
            .data2 = edges[i].typed,
        };
        D_PostEvent(&event);
    }
    /* The open menu took the mouse events with a button down, so play
     * may have missed a button still held: tell it again. */
    if (menu_was_open && !menuactive)
        input_resync_mouse(&session.input);
    menu_was_open = menuactive;
    count = input_take_mouse(&session.input, mice);
    for (int i = 0; i < count; i++) {
        event_t event = {
            .type = ev_mouse,
            .data1 = mice[i].buttons,
            .data2 = mice[i].dx,
            .data3 = mice[i].dy,
        };
        D_PostEvent(&event);
    }
}

void doom_run(int argc, char **argv)
{
    session.quit = I_Quit;
    doomgeneric_Create(argc, argv);
    for (;;)
        doomgeneric_Tick();
}
