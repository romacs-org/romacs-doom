/* main.c: romacs-game-doom, Doom in a Romacs buffer.
 *
 *   romacs-game-doom --frame-socket PATH [--test-pattern] [DOOM-ARGS...]
 *
 * Listens on PATH for Romacs's surface-frames connection, prints one ready
 * line on stdout, then reads key edges as NDJSON on stdin.  Arguments it
 * does not know (-iwad FILE, -warp 1 1, ...) go to Doom. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "doom_backend.h"
#include "doomgeneric.h"
#include "session.h"
#include "test_pattern.h"

static void usage(FILE *out)
{
    fputs("usage: romacs-game-doom --frame-socket PATH [--test-pattern] [DOOM-ARGS...]\n"
          "  --frame-socket PATH  listen here for Romacs's surface-frames connection\n"
          "  --test-pattern       paint an animated test pattern instead of Doom (no WAD)\n"
          "  DOOM-ARGS            passed to Doom, e.g. -iwad freedoom1.wad\n",
          out);
}

int main(int argc, char **argv)
{
    const char *socket_path = NULL;
    bool test_pattern = false;
    char **rest = calloc((size_t)argc + 2, sizeof *rest);
    int nrest = 0;
    if (!rest)
        return 1;
    rest[nrest++] = argv[0];
    /* Errors go to stderr, never to a desktop dialog nobody sees. */
    rest[nrest++] = "-nogui";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--frame-socket") == 0 && i + 1 < argc) {
            socket_path = argv[++i];
        } else if (strncmp(argv[i], "--frame-socket=", 15) == 0) {
            socket_path = argv[i] + 15;
        } else if (strcmp(argv[i], "--test-pattern") == 0) {
            test_pattern = true;
        } else if (strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        } else {
            rest[nrest++] = argv[i];
        }
    }
    if (!socket_path || !*socket_path) {
        usage(stderr);
        return 2;
    }
    session_start(socket_path, DOOMGENERIC_RESX, DOOMGENERIC_RESY);
    if (test_pattern)
        test_pattern_run(DOOMGENERIC_RESX, DOOMGENERIC_RESY);
    else
        doom_run(nrest, rest);
    return 0;
}
