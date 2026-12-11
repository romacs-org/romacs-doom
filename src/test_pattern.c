/* test_pattern.c: a WAD-free frame source for smoke tests.
 *
 * An animated plasma over a checkerboard at 35 frames a second, with a
 * white square the arrow keys (or WASD) and the mouse move: it shows
 * frames, key edges and mouse motion all reach the program, over the
 * same protocol as Doom. */
#include "test_pattern.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>

#include "doomkeys.h"
#include "session.h"

#define FRAME_MS (1000 / 35)
#define SQUARE 32

static uint8_t channel(double v)
{
    return (uint8_t)(127.5 + 127.5 * v);
}

static void render(uint32_t *pixels, uint32_t width, uint32_t height, double t, int sx, int sy)
{
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            double u = x / 40.0, v = y / 40.0;
            double p = sin(u + t) + sin(v - t * 0.7) + sin((u + v) * 0.5 + t * 1.3);
            uint8_t r = channel(sin(p)), g = channel(sin(p + 2.1)), b = channel(sin(p + 4.2));
            if (((x / 40) ^ (y / 40)) & 1) {
                r = (uint8_t)(r * 3 / 4);
                g = (uint8_t)(g * 3 / 4);
                b = (uint8_t)(b * 3 / 4);
            }
            bool square = (int)x >= sx && (int)x < sx + SQUARE && (int)y >= sy && (int)y < sy + SQUARE;
            pixels[y * width + x] = square ? 0xffffffu : ((uint32_t)r << 16 | (uint32_t)g << 8 | b);
        }
    }
}

void test_pattern_run(uint32_t width, uint32_t height)
{
    uint32_t *pixels = malloc((size_t)width * height * sizeof *pixels);
    if (!pixels)
        abort();
    int sx = (int)(width - SQUARE) / 2, sy = (int)(height - SQUARE) / 2;
    int dx = 0, dy = 0;
    uint32_t start = session_ticks_ms();
    for (;;) {
        uint32_t frame = session_ticks_ms();
        struct input_event edge;
        while (input_pop(&session.input, &edge)) {
            int d = edge.pressed ? 1 : 0;
            switch (edge.key) {
            case KEY_LEFTARROW: case KEY_STRAFE_L: dx = -d; break;
            case KEY_RIGHTARROW: case KEY_STRAFE_R: dx = d; break;
            case KEY_UPARROW: dy = -d; break;
            case KEY_DOWNARROW: dy = d; break;
            }
        }
        struct input_mouse mice[INPUT_MOUSE_EVENTS] = { { 0 } };
        int moved = input_take_mouse(&session.input, mice) == 1;
        sx = ((sx + dx * 4 + moved * mice[0].dx) % (int)width + (int)width) % (int)width;
        sy = ((sy + dy * 4 + moved * mice[0].dy) % (int)height + (int)height) % (int)height;
        render(pixels, width, height, (frame - start) / 1000.0, sx, sy);
        session_present(pixels);
        int spent = (int)(session_ticks_ms() - frame);
        session_pump(spent < FRAME_MS ? FRAME_MS - spent : 0);
    }
}
