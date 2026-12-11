# romacs-game-doom: Doom in a Romacs buffer over surface-frames.

CC      ?= cc
PREFIX  ?= $(HOME)/.local
BINDIR  ?= $(PREFIX)/bin
DATADIR ?= $(if $(XDG_DATA_HOME),$(XDG_DATA_HOME),$(HOME)/.local/share)/romacs-game-doom

EMACS   ?= emacs
BUILD   := build
PROGRAM := romacs-game-doom
VENDOR  := vendor/doomgeneric

RES     := -DDOOMGENERIC_RESX=640 -DDOOMGENERIC_RESY=400
CFLAGS  ?= -O2 -g
# Our own code builds without warnings at -Wall -Wextra.
OUR_CFLAGS    := $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic -D_DEFAULT_SOURCE $(RES) \
                 -Isrc -I$(VENDOR)
# The vendored engine is upstream's: build it as it is, quietly.
VENDOR_CFLAGS := $(CFLAGS) -std=gnu99 -w -fcommon -DNORMALUNIX -DLINUX -D_DEFAULT_SOURCE $(RES)
LDLIBS  := -lm

CORE_SRC := src/wire.c src/channel.c src/frames.c src/keymap.c src/input.c src/control.c
APP_SRC  := $(CORE_SRC) src/session.c src/doom_backend.c src/test_pattern.c src/main.c
VENDOR_SRC := $(wildcard $(VENDOR)/*.c)

APP_OBJ    := $(APP_SRC:src/%.c=$(BUILD)/src/%.o)
CORE_OBJ   := $(CORE_SRC:src/%.c=$(BUILD)/src/%.o)
VENDOR_OBJ := $(VENDOR_SRC:$(VENDOR)/%.c=$(BUILD)/vendor/%.o)

FREEDOOM_API := https://api.github.com/repos/freedoom/freedoom/releases/latest

.PHONY: all test test-lisp install uninstall clean fetch-freedoom

all: $(PROGRAM)

$(PROGRAM): $(APP_OBJ) $(VENDOR_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/src/%.o: src/%.c $(wildcard src/*.h) | $(BUILD)/src
	$(CC) $(OUR_CFLAGS) -MMD -c $< -o $@

$(BUILD)/vendor/%.o: $(VENDOR)/%.c | $(BUILD)/vendor
	$(CC) $(VENDOR_CFLAGS) -c $< -o $@

$(BUILD)/tests/%: tests/%.c $(CORE_OBJ) | $(BUILD)/tests
	$(CC) $(OUR_CFLAGS) -o $@ $< $(CORE_OBJ) $(LDLIBS)

$(BUILD)/src $(BUILD)/vendor $(BUILD)/tests:
	mkdir -p $@

test: $(PROGRAM) $(BUILD)/tests/test_protocol
	$(BUILD)/tests/test_protocol ./$(PROGRAM)

# The Lisp side, in Romacs (EMACS=romacs) or a GNU Emacs.  LISP_PATH adds
# directories to load from, such as one with Romacs's romacs-surface.el.
test-lisp: $(PROGRAM)
	$(EMACS) --batch -Q -L lisp $(addprefix -L ,$(LISP_PATH)) -l tests/romacs-doom-tests.el \
	  -f ert-run-tests-batch-and-exit

install: $(PROGRAM)
	install -Dm755 $(PROGRAM) $(DESTDIR)$(BINDIR)/$(PROGRAM)

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(PROGRAM)

# Freedoom Phase 1, the free Doom IWAD, from its latest GitHub release.
fetch-freedoom:
	@set -eu; \
	if [ -f "$(DATADIR)/freedoom1.wad" ]; then \
	  echo "already present: $(DATADIR)/freedoom1.wad"; exit 0; fi; \
	tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	url=$$(curl -fsSL "$(FREEDOOM_API)" \
	  | grep -o '"browser_download_url": *"[^"]*/freedoom-[0-9.]*\.zip"' \
	  | head -n1 | sed 's/.*"\(https[^"]*\)"/\1/'); \
	test -n "$$url" || { echo "no Freedoom release zip found at $(FREEDOOM_API)" >&2; exit 1; }; \
	echo "fetching $$url"; \
	curl -fL --proto '=https' -o "$$tmp/freedoom.zip" "$$url"; \
	mkdir "$$tmp/out"; \
	unzip -q -j "$$tmp/freedoom.zip" '*/freedoom1.wad' -d "$$tmp/out"; \
	mkdir -p "$(DATADIR)"; \
	install -m644 "$$tmp/out/freedoom1.wad" "$(DATADIR)/freedoom1.wad"; \
	echo "installed $(DATADIR)/freedoom1.wad"

clean:
	rm -rf $(BUILD) $(PROGRAM)

-include $(APP_OBJ:.o=.d)
