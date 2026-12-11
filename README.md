# romacs-game-doom

Doom in a Romacs buffer. It is a standalone C program (the
[doomgeneric](https://github.com/ozkl/doomgeneric) engine) plus one Emacs Lisp
file, and it has no Rust or Romacs build dependency. Romacs finds it at run
time as an optional external service, following Romacs's `CONTRACT.md`.

```
Romacs                                        romacs-game-doom
──────                                        ────────────────
lisp/romacs-doom.el ── stdin: key edges (NDJSON) ──▶ session ── input ──▶ Doom
                    ◀─ stdout: one ready line ────
display runtime ◀──── frame socket: romacs-record ── frames ◀── DG_DrawFrame
                      surface-frames v1, memfd
```

## Build

```sh
make              # builds ./romacs-game-doom (C11, -Wall -Wextra clean)
make test         # protocol, key and control tests, then end-to-end runs
make install      # installs ~/.local/bin/romacs-game-doom
make fetch-freedoom
```

`make fetch-freedoom` downloads Freedoom Phase 1 from the latest Freedoom
GitHub release and installs it as
`~/.local/share/romacs-game-doom/freedoom1.wad`. Freedoom is a free IWAD.
Any Doom IWAD works.

To lint the Lisp, run this, pointing `--root` at a Romacs tree that has
external surfaces:

```sh
romacs --batch -l romacs-lint -f romacs-lint-batch --root ROMACS-TREE \
  lisp/romacs-doom.el tests/romacs-doom-tests.el
```

`make test-lisp EMACS=romacs` (or a GNU Emacs) runs the Lisp tests. They
drive the real program through its whole lifecycle, with Romacs's surface
functions stubbed out.

## Play

```elisp
(add-to-list 'load-path "/path/to/romacs-game-doom/lisp")
(require 'romacs-doom)
```

Then run `M-x romacs-doom`. Use `C-u M-x romacs-doom` to choose the WAD.
`M-x romacs-doom-fullscreen` starts it fullscreen, as does `M-x romacs-doom`
when `romacs-doom-start-fullscreen` is set.

The game fills its window, less one column at the right: a line as wide as
the window would be truncated, showing only `$`. Romacs draws a surface's pixels 1:1 in device
pixels, so the game is told the window's size in device pixels, HiDPI scale
included, and again whenever that size settles on a new value. It fits its
640×400 picture inside, as large as fits with its shape kept, centred, with
black bars where the shapes differ. It is fitted again when the window's
size changes, when another window showing the game is selected, and when the
frame gets the focus back, which it may on a monitor of another scale. Pixels are scaled by nearest neighbour, so
they stay square and sharp. `C-c C-f` shows the game alone, with no header,
mode line, pane header or other windows, filling the Romacs frame edge to
edge. It also sets the frame's `fullscreen` parameter; where the window
manager owns fullscreen (a tiling one such as Hyprland), use its key to
make the frame fill the monitor. `C-c C-f` again, `C-c
C-q`, or killing the buffer puts the windows, header and frame back as they
were.

The program comes from `romacs-doom-program`. If that is unset, it is looked
for on `exec-path`, then beside the Lisp file. The WAD comes from
`romacs-doom-wad`. If that is unset, the first of `freedoom1.wad`,
`freedoom2.wad`, `doom1.wad`, `doom.wad` and `doom2.wad` is used, searched in
`~/.local/share/romacs-game-doom/`, `/usr/share/games/doom/` and
`/usr/share/doom/`. If either one is missing, the command says what is missing
and how to get it.

Doom runs in `~/.local/share/romacs-game-doom/`, and keeps its settings and
saves there.

| Keys | Doom |
|---|---|
| Arrows, W/S | move, turn |
| A/D | strafe |
| Ctrl, F | fire |
| Space, E | use |
| Shift | run |
| Alt | strafe modifier |
| 1–9 | weapons |
| Enter, Escape, Tab | menu, back, map |
| F1–F12 | help, save, load, ... |
| `C-c C-f` | fullscreen, and back |
| `C-c C-q` | end the game |

Every letter also types itself, so the cheats work. A key the game uses does
nothing as an Emacs key, on its own or with Control, Meta or Shift held, so
firing, strafing and running never kill text, start a search, set the mark or
take a prefix argument. Only `C-x`, `M-x`, `C-g` and the `C-c` keys keep their
usual meaning. Every held key is released when the game loses
the keyboard: when its window shows another buffer or is deselected, or when
the frame loses focus. Key edges that arrive while no game is shown go to
whatever handled `romacs-key-edge` before Doom did. That handler is bound
again when the last Doom buffer goes.

## How it works

### Control channel: stdin and stdout, NDJSON

Once the frame socket is listening, the program prints one line and flushes
it:

```json
{"type":"ready","frame_socket":"PATH","width":640,"height":400}
```

Nothing else is ever written to stdout, but it stays open until the program
exits: GNU Emacs treats a running process's closed stdout as always readable
and polls it in a busy loop. The engine's own output goes to
stderr. The program then reads these lines:

```json
{"type":"key","code":"KeyW","pressed":true,"repeat":false}
{"type":"reset"}
{"type":"resize","width":1920,"height":1080}
{"type":"quit"}
```

`resize` gives the size to paint, in device pixels. Each edge is kept between
64 and 8192, and past 8 Mi pixels (two frames must fit romacs-record's 64 MiB
region, which 3840×2160 does) both edges shrink by one factor.
`romacs-doom.el` applies the same bounds, so its surface is always the size
of the frames.

`code` is a W3C `KeyboardEvent.code`. A repeat of a held key sends another
key-down. A repeat of a key that isn't held, for example after a `reset`, is
dropped. `reset` releases exactly the keys that are held. The input queue
always keeps room for those releases, and Doom gets at most 63 events a tic
(its event ring holds 63), so no release is ever lost. Malformed lines, and lines over 1 KiB, are reported on stderr
and ignored.

### Frame socket: romacs-record, surface-frames v1

`--frame-socket PATH` is a private `AF_UNIX` stream socket with mode 0600.
PATH must not exist. If anything is already there, the program exits with
status 1 and leaves it alone. `romacs-doom.el` uses a fresh private directory
for each game. The program accepts a single connection, then unlinks the path, but
only if the file there is still the socket it bound.

- **Header.** `seq u64le, class u16le, kind u16le, len u32le`. Strings are a
  `u32le` length followed by UTF-8.
- **Hello.** `seq 0, class 0, kind 0`. Both sides send one. It contains
  `"ROMACSR\n"`, the framing hash `0xf7089680e3aaab94` (FNV-1a of
  romacs-record's `FRAMING`), epoch 0, the pid, and one class:
  `(5, 1, 1, "surface-frames")`. A peer that has a different framing hash or
  lacks surface-frames v1 is refused.
- **`REGION_MAP` (5/1).** `region_id u64, size u64`. It carries one memfd as
  `SCM_RIGHTS` on its first byte. The region is two W×H×4 slots, 640×400 until
  a `resize`, sealed with `F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL`, because
  romacs-record's region reader refuses a region that could be resized. A
  `resize` maps a new region under the next id (2, 3, ...), then unmaps the
  old one. Before Romacs connects, the new region simply becomes the first.
- **`SHM_PAINT` (5/3).** `producer u64 (1), seq u64 (1, 2, ...), region_id u64,
  offset u64, width u32, height u32, stride u32, format u32`, 48 bytes.
  `format` is 2, `BGRA8_SRGB`. doomgeneric's `0x00RRGGBB` words with alpha
  set are already B, G, R, A in memory.
- **`ACK` (5/5).** Sent by Romacs: `producer u64, seq u64`.
- **`REGION_UNMAP` (5/2).** `region_id u64`. Sent after a resize's new map,
  and on a clean exit.

At most one paint is in flight at a time. A new frame goes into the slot
Romacs is not reading. Frames that arrive before the ACK replace that staged
frame, which is painted as soon as the ACK arrives. The game loop never waits
for Romacs. A frame equal to the last one is not painted again. Doom draws
about twice per tic, so this halves the paints while playing, and a paused
game or a menu sends almost none. The margins of a fresh region are made
black once. Each frame then writes only the picture: one scaled row per
distinct source row, with repeated rows copied. A 3840×2160 frame takes
about 2 ms.

### Lifetime

The program exits cleanly, with status 0 and the socket removed, on any of
these:

- end of stdin;
- the frame socket closing;
- `quit`, or the game's own Quit (F10, then y);
- SIGTERM, SIGINT or SIGHUP;
- a peer that fails the hello.

SIGPIPE is ignored. On the Lisp side, killing the buffer or changing its major
mode sends `quit`, closes stdin, and kills the process if it is still running
after 2 s. It also frees
the surface and the stream, and deletes the private socket directory under
`$XDG_RUNTIME_DIR`. The process sentinel reports an exit in the header line.

### Source

| File | Role |
|---|---|
| `src/wire.[ch]` | romacs-record header and hello, surface-frames payloads (pure) |
| `src/channel.[ch]` | `sendmsg`/`recvmsg` with `SCM_RIGHTS`, bounded record decoder |
| `src/frames.[ch]` | the producer: socket, sealed regions, resize, paint/ACK flow |
| `src/scale.[ch]` | the picture fitted into the output: lookup tables, blit (pure) |
| `src/keymap.[ch]`, `src/input.[ch]` | key codes to Doom keys, held-key tracking |
| `src/control.[ch]` | the NDJSON parser and line reader (pure) |
| `src/session.[ch]` | poll loop, signals, the ready line, clean exit |
| `src/doom_backend.c` | doomgeneric's `DG_*` hooks and `I_GetEvent` |
| `src/test_pattern.c` | `--test-pattern`: an animated frame source that needs no WAD |
| `lisp/romacs-doom.el` | the mode, the commands, key routing, sizing, fullscreen, lifecycle |
| `vendor/doomgeneric/` | the engine (see `VENDORED.md`) |

### Romacs functions used

`romacs-doom.el` uses these Romacs functions. All the calls are in its
"Romacs surfaces" section:

- `(romacs-surface-connect-stream PATH)` returns STREAM.
- `(romacs-surface-bind STREAM PRODUCER)` returns a surface ID, or nil when
  there is no display.
- `(romacs-surface-detach-stream STREAM)`
- `(romacs-surface-destroy ID)`
- `(romacs-device-scale FRAME)`, device pixels per frame pixel. Without it the
  scale is taken as 1.

These are defined in Romacs's `crates/romacs-vm/src/prims/surface.rs`.

It also relies on key edges, which Romacs does not have yet. The form it
assumes is:

- `romacs-key-edge-events`, which is buffer-local.
- `romacs-key-edge` events on `special-event-map`, of the form
  `(romacs-key-edge CODE PRESSED REPEAT MODS)`, or `(romacs-key-edge reset)`
  when focus is lost.

If any of these is missing, `M-x romacs-doom` says that this Romacs cannot
show external surfaces.

## Licence

GPL-2.0-or-later (`LICENSE`), the licence of the Doom source release.
