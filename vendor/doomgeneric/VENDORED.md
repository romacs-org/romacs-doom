# Vendored doomgeneric

Upstream: https://github.com/ozkl/doomgeneric, commit
`e257a09527062bfb986b6e5e0780839b6cbd5b71`, licence GPL-2.0 (`LICENSE`).

Kept: the engine sources upstream's Linux `Makefile` builds, and every
header, unmodified.

Removed:

- the platform backends (`doomgeneric_{allegro,emscripten,linuxvt,sdl,soso,sosox,win,xlib}.c`)
  and their sound and music drivers (`i_allegro*.c`, `i_sdl*.c`);
- `i_input.c`, replaced by `src/doom_backend.c` (its one-byte `DG_GetKey`
  cannot carry both the key Doom acts on and the character it types);
- sources upstream does not build (`gusconf.c`, `mus2mid.c`, `icon.c`, ...),
  build files, project files and screenshots.

To update: copy the same set from a newer commit, record it here, and run
`make && make test`.
