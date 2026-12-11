# romacs-doom

Doom in a Romacs buffer. It is a standalone C program (`romacs-game-doom`,
built on [doomgeneric](https://github.com/ozkl/doomgeneric)) plus one Emacs
Lisp file, with no Rust or Romacs build dependency. Romacs talks to it at
run time as an optional external graphical extension over `surface-frames`
v1.

![Doom running in a Romacs buffer beside live Elisp key-remap config](docs/screenshot.png)

```
Romacs                                        romacs-game-doom
──────                                        ────────────────
lisp/romacs-doom.el ── stdin: keys, mouse (NDJSON) ▶ session ── input ──▶ Doom
                    ◀─ stdout: ready, fps ────────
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
`${XDG_DATA_HOME:-~/.local/share}/romacs-game-doom/freedoom1.wad`
(an unset or empty `XDG_DATA_HOME` falls back to `~/.local/share`).
Freedoom is a free IWAD. Any Doom IWAD works.

To lint the Lisp, run this, pointing `--root` at a Romacs tree that has
external surfaces:

```sh
romacs --batch -l romacs-lint -f romacs-lint-batch --root ROMACS-TREE \
  lisp/romacs-doom.el tests/romacs-doom-tests.el
```

`make test-lisp EMACS=romacs` (or a GNU Emacs) runs the Lisp tests. They
drive the real program through its whole lifecycle, with Romacs's surface
and pointer functions stubbed out and its input functions called as
Romacs calls them. The tests of what `romacs-surface-view-mode` gives
(the chrome, fullscreen, the game itself) need Romacs's
`lisp/graphics/romacs-surface.el`, and are skipped without it; in a GNU
Emacs, `make test-lisp LISP_PATH=DIR` loads it from DIR.

## Play

```elisp
(add-to-list 'load-path "/path/to/romacs-game-doom/lisp")
(require 'romacs-doom)
```

Then run `M-x romacs-doom`. Use `C-u M-x romacs-doom` to choose the WAD.
`M-x romacs-doom-fullscreen` starts a new game fullscreen, as does
`M-x romacs-doom` when `romacs-doom-start-fullscreen` is set.

The game fills its window. Its frames are always Doom's own 640×400, and
Romacs scales them to the window on the GPU: as large as fits, at the 4:3
shape Doom was drawn for (`romacs-doom-aspect`; 1.6 shows the pixels
square), centred on black, scaled by nearest neighbour so the pixels stay
sharp. When several windows show the game, its surface takes the smallest
width and height among them, so each shows the whole picture.

The Doom buffer's mode derives from Romacs's `romacs-surface-view-mode`,
which hides the cursor, fringes and scroll bars, and makes a press of the
left button only select the window, so the click that captures the
pointer starts no region drag. `C-c C-f` is its fullscreen: the game
alone, with no header, mode line, pane header or other windows, on a
fullscreen frame. `C-c C-f` again, `C-c C-q`, or killing the buffer puts
the windows, header and frame back as they were.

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
| Mouse, once captured | turn |
| Left button | fire |
| Right button | strafe (with mouse motion), use (double-click) |
| Middle button | forward |
| Arrows, W/S | move, turn |
| `C-n` / `C-p`, `C-f` / `C-b` | menu navigation (`ArrowDown`/`Up`, `ArrowRight`/`Left`) |
| A/D | strafe |
| Ctrl, F | fire |
| Space, E | use |
| Shift | run |
| Alt | strafe modifier |
| 1–9 | weapons |
| Enter, Escape, Tab | menu, back, map |
| F1–F12 | help, save, load, ... |
| `C-c m` | capture the mouse, and give it back |
| `C-c C-f` | fullscreen, and back |
| `C-c C-q` | end the game |

Every letter also types itself, so the cheats work. A key the game uses does
nothing as an Emacs key, on its own or with Control, Meta or Shift held, so
firing, strafing and running never kill text, start a search, set the mark or
take a prefix argument. Only `C-x`, `M-x`, `C-g` and the `C-c` keys keep their
usual meaning. Customize `romacs-doom-key-remaps` to remap physical keys or
chords live (for example, `((control "KeyN") . "ArrowDown")` or
`("ControlLeft" . nil)` to ignore a key).

A left click on the game captures the pointer for mouselook (the click
itself does not fire); when windowed, the header line shows the live frame
rate (`N fps`) and `mouse: locked` or `click to aim`. Captured, sideways
motion turns the view, scaled by `romacs-doom-mouse-sensitivity` (3.0). Up
and down does nothing, as in modern Doom, unless `romacs-doom-mouse-novert`
is nil: then it walks, as vanilla Doom did. `C-c m` captures the mouse and
gives it back.

Every held key and button is let go, and the pointer given back, when the
game loses the keyboard: when its window shows another buffer or is
deselected, when the frame loses focus, or when the capture is lost.

## How it works

### Control channel: stdin and stdout, NDJSON

Once the frame socket is listening, the program prints one line and flushes
it:

```json
{"type":"ready","frame_socket":"PATH","width":640,"height":400}
```

While frames are live, stdout also emits a non-blocking frame-rate line once
per second and stays open until the program exits (GNU Emacs treats a
running process's closed stdout as always readable and polls it in a busy
loop):

```json
{"type":"stats","fps":70}
```

The engine's own output goes to stderr. The program then reads these lines:

```json
{"type":"key","code":"KeyW","pressed":true,"repeat":false}
{"type":"mouse","dx":12.5,"dy":0,"buttons":1}
{"type":"reset"}
{"type":"quit"}
```

`mouse` is relative motion since the last one, whole or fractional, either
sign, and the mask of buttons held in Doom's bits: 1 fire, 2 strafe, 4
forward. Doom takes one mouse event a tic, its motion assigned rather than
added, so the program adds motion up between tics and posts one `ev_mouse`
a tic. Fractions carry to the next tic, so slow aiming is smooth, and a tic's
turn is bounded to 2048 units (90°), as Doom's 16-bit turn would otherwise
wrap. Doom's open menu takes a mouse event that moves it, or has fire or
strafe down, as a menu key, and play never sees it; an event with
nothing down and no motion it passes on. So a change of buttons goes
without motion, which waits a tic, and when any button goes up, or a
`reset` came, an all-up event goes first, then the buttons still held.
As the menu closes, the buttons held are posted again, as play may have
missed one the menu took.
A button pressed and released within one tic is still down for that
tic, so a quick click fires. Doom's `usemouse` is 0 in doomgeneric, but only
the `-testcontrols` speed box reads it; `G_Responder` takes `ev_mouse`
regardless, times `(mouse_sensitivity + 5) / 10`, 1 by default.

`code` is a W3C `KeyboardEvent.code`. A repeat of a held key sends another
key-down. A repeat of a key that isn't held, for example after a `reset`, is
dropped. `reset` releases exactly the keys that are held, and tells Doom
every mouse button is up, even if it was told so before. The input queue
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
  `SCM_RIGHTS` on its first byte. The region, id 1, is two 640×400×4 slots
  (2 MB), made once and never resized, sealed with `F_SEAL_SHRINK |
  F_SEAL_GROW | F_SEAL_SEAL`, because romacs-record's region reader refuses
  a region that could be resized.
- **`SHM_PAINT` (5/3).** `producer u64 (1), seq u64 (1, 2, ...), region_id u64,
  offset u64, width u32, height u32, stride u32, format u32`, 48 bytes.
  `format` is 2, `BGRA8_SRGB`. doomgeneric's `0x00RRGGBB` words with alpha
  set are already B, G, R, A in memory.
- **`ACK` (5/5).** Sent by Romacs: `producer u64, seq u64`.
- **`REGION_UNMAP` (5/2).** `region_id u64`. Sent on a clean exit.

At most one paint is in flight at a time. A new frame goes into the slot
Romacs is not reading. Frames that arrive before the ACK replace that staged
frame, which is painted as soon as the ACK arrives. The game loop never waits
for Romacs. A frame equal to the last one is not painted again. Doom draws
about twice per tic, so this halves the paints while playing, and a paused
game or a menu sends almost none. A frame is copied into its slot with
alpha set; scaling to the window is Romacs's, on the GPU.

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
| `src/frames.[ch]` | the producer: socket, the sealed region, paint/ACK flow |
| `src/keymap.[ch]`, `src/input.[ch]` | key codes to Doom keys, held-key tracking, mouse motion and buttons per tic |
| `src/control.[ch]` | the NDJSON parser and line reader (pure) |
| `src/session.[ch]` | poll loop, signals, the ready line, clean exit |
| `src/doom_backend.c` | doomgeneric's `DG_*` hooks and `I_GetEvent` |
| `src/test_pattern.c` | `--test-pattern`: an animated frame source that needs no WAD |
| `lisp/romacs-doom.el` | the mode, the commands, key and pointer routing, sizing, fullscreen, lifecycle |
| `vendor/doomgeneric/` | the engine (see `VENDORED.md`) |

### Romacs functions used

`romacs-doom.el` uses these Romacs functions. All the calls are in its
"Romacs surfaces" section:

- `(romacs-surface-connect-stream PATH)` returns STREAM.
- `(romacs-surface-bind STREAM PRODUCER)` returns a surface ID, or nil when
  there is no display.
- `(romacs-surface-detach-stream STREAM)`
- `(romacs-surface-destroy ID)`
- `(romacs-surface-capture-pointer ID)`: lock and hide the pointer over
  surface ID, its motion relative; the answer comes as a `capture` event.
- `(romacs-surface-release-pointer)`
- `romacs-surface-view-mode`, the parent mode, and
  `romacs-surface-view-toggle-fullscreen`, from
  `lisp/graphics/romacs-surface.el`.

The surface is shown with the display property
`(surface :id ID :width W :height H :fit contain :aspect A :filter nearest)`
on a character with a black background, which shows in the bars around the
picture.

Input comes through two buffer-local functions of Romacs's
`lisp/vm/keyboard.el`:

- `romacs-key-edge-function`, called `(CODE PRESSED REPEAT MODIFIERS)` for
  each physical key press and release while the buffer's window is
  selected: CODE the W3C code string, or `reset` when every key was let go.
  A non-nil value turns key edges on.
- `romacs-surface-pointer-function`, called `(ID KIND U V DATA MODIFIERS)`:
  KIND `down` or `up` with DATA the button 1–5, `relative` with DATA
  `(DX . DY)` in pixels, down positive, `capture` with DATA `active`,
  `released` or `(failed REASON)`, and `reset`.

If any of these is missing, `M-x romacs-doom` says this Romacs is too old.

## Licence

GPL-2.0-or-later (`LICENSE`), the licence of the Doom source release.
