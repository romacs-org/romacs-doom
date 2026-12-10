/* doom_backend.c: doomgeneric's platform layer, over the session.
 *
 * Implements the DG_* hooks and replaces doomgeneric's i_input.c: its
 * single-byte DG_GetKey cannot carry both the key Doom acts on and the
 * character it types, which cheats and savegame names read. */
#include <stdint.h>

#include "doomgeneric.h"
#include "d_event.h"
#include "i_system.h"

#include "doom_backend.h"
#include "session.h"

/* Typed characters come from the key's own table entry (data2), not from
 * the vanilla emulation of a bug. */
int vanilla_keyboard_mapping = 0;

void DG_Init(void)
{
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

void I_GetEvent(void)
{
    struct input_event edge;
    session_pump(0);
    while (input_pop(&session.input, &edge)) {
        event_t event = {
            .type = edge.pressed ? ev_keydown : ev_keyup,
            .data1 = edge.key,
            .data2 = edge.typed,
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
