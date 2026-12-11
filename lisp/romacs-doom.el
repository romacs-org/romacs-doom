;;; romacs-doom.el --- Play Doom in a Romacs buffer  -*- lexical-binding: t -*-

;; SPDX-License-Identifier: GPL-2.0-or-later
;; Version: 0.1.0
;; Keywords: games
;; URL: https://github.com/ozkl/doomgeneric (engine)

;;; Commentary:

;; `M-x romacs-doom' runs Doom in a buffer.  The game is an external
;; program, `romacs-game-doom' (C, doomgeneric), that Romacs finds at run
;; time and never builds; this file is the glue.
;;
;; Two channels join them:
;;
;; - Frames: the program listens on a private unix socket and speaks
;;   romacs-record's `surface-frames' class v1 there.  It passes one
;;   sealed memfd holding two 640x400 frame slots, then paints a slot per
;;   frame; Romacs acknowledges each paint.  Lisp only connects the
;;   socket to a surface (`romacs-surface-connect-stream',
;;   `romacs-surface-bind') and shows that surface with a
;;   `(surface :id ID ...)' display property.  No pixel passes through
;;   Lisp, and the game never resizes: Romacs scales the frames to the
;;   window on the GPU, nearest neighbour, at the 4:3 shape Doom was drawn
;;   for (`romacs-doom-aspect'), black around.
;;
;; - Control: NDJSON on the program's stdin and stdout.  It prints one
;;   ready line, then reads input:
;;     {"type":"key","code":"KeyW","pressed":true,"repeat":false}
;;     {"type":"mouse","dx":12.5,"dy":0,"buttons":1}
;;     {"type":"reset"}   release every held key and button (focus lost)
;;     {"type":"quit"}
;;
;; In a Doom buffer `romacs-key-edge-function' gets physical key presses
;; and releases (W3C key codes), which the game needs to stop walking,
;; and `romacs-surface-pointer-function' gets the mouse on the game.  A
;; click captures the pointer for mouselook: motion then turns, the left
;; button fires, the right strafes; C-c m toggles the capture.  Every
;; key the game may use, alone or with Control, Meta or Shift held (fire,
;; strafe, run), is bound to `ignore' in the buffer, so playing neither
;; edits, searches, sets the mark nor beeps; C-x, M-x and C-g work as
;; everywhere, C-c C-f toggles fullscreen and C-c C-q ends the game.
;;
;; Doom needs an IWAD.  Freedoom is free: `make fetch-freedoom' in the
;; romacs-game-doom repository puts freedoom1.wad where
;; `romacs-doom-wad' looks.

;;; Code:

(require 'seq)
(require 'subr-x)
(require 'romacs-key-hint nil t)
(require 'romacs-surface nil t)

;;;; Options

(defgroup romacs-doom nil
  "Doom in a Romacs buffer, through the external romacs-game-doom program."
  :group 'games
  :prefix "romacs-doom-")

(defconst romacs-doom--here
  (file-name-directory (or load-file-name buffer-file-name default-directory))
  "The directory this file was loaded from.")

(defcustom romacs-doom-program nil
  "The romacs-game-doom program, or nil to search for it.
nil looks on `exec-path', then beside this file and in its parent
directory (a checkout of the romacs-game-doom repository)."
  :type '(choice (const :tag "Search" nil) file)
  :group 'romacs-doom)

(defcustom romacs-doom-data-directory
  (let ((xdg (getenv "XDG_DATA_HOME")))
    (expand-file-name "romacs-game-doom"
                      (if (and xdg (not (string-empty-p xdg)))
                          xdg
                        (expand-file-name "~/.local/share"))))
  "Where WADs are looked for first, and where Doom keeps its settings and saves.
The game runs in this directory."
  :type 'directory
  :group 'romacs-doom)

(defcustom romacs-doom-wad-directories
  '("/usr/share/games/doom" "/usr/share/doom" "/usr/local/share/games/doom")
  "Directories searched for an IWAD after `romacs-doom-data-directory'."
  :type '(repeat directory)
  :group 'romacs-doom)

(defcustom romacs-doom-wad-names
  '("freedoom1.wad" "freedoom2.wad" "doom1.wad" "doom.wad" "doom2.wad")
  "IWAD file names searched for, in order of preference."
  :type '(repeat string)
  :group 'romacs-doom)

(defcustom romacs-doom-wad nil
  "The IWAD to play, or nil to use the first one found.
nil searches `romacs-doom-data-directory', then
`romacs-doom-wad-directories', for `romacs-doom-wad-names'."
  :type '(choice (const :tag "Search" nil) file)
  :group 'romacs-doom)

(defcustom romacs-doom-start-fullscreen nil
  "Whether `romacs-doom' starts a new game fullscreen.
\\[romacs-doom-toggle-fullscreen] in the game toggles it."
  :type 'boolean
  :group 'romacs-doom)

(defcustom romacs-doom-aspect (/ 4.0 3.0)
  "The shape the game is shown at, width over height.
Doom drew its 320x200 pixels for a 4:3 screen, so they were taller than
wide; 1.6 shows them square."
  :type 'number
  :group 'romacs-doom)

(defcustom romacs-doom-mouse-sensitivity 3.0
  "How far the view turns for the pointer's motion while it is captured.
Doom turns 1/8192 of a circle per unit, before its own sensitivity."
  :type 'number
  :group 'romacs-doom)

(defcustom romacs-doom-mouse-novert t
  "Whether moving the captured pointer up and down does nothing.
nil walks forward and back with it, as vanilla Doom did."
  :type 'boolean
  :group 'romacs-doom)

(defcustom romacs-doom-key-remaps
  '(((control "KeyN") . "ArrowDown")
    ((control "KeyP") . "ArrowUp")
    ((control "KeyF") . "ArrowRight")
    ((control "KeyB") . "ArrowLeft"))
  "Remappings applied to physical key edges before sending them to Doom.
Each entry is (SPEC . TARGET).  SPEC is either a W3C key code string
\(such as \"KeyH\") or a chord list (MOD ... CODE) (such as
\(control \"KeyN\")) where every listed modifier must be held; the first
matching entry wins.  TARGET is a replacement W3C key code string, or
nil to ignore the key completely (for instance (\"ControlLeft\" . nil)).
Active remaps are tracked per physical key so releasing a key after its
modifier still releases TARGET cleanly."
  :type '(alist :key-type (choice string (repeat (choice symbol string)))
                :value-type (choice string (const :tag "Ignore" nil)))
  :group 'romacs-doom)

(defcustom romacs-doom-extra-arguments nil
  "More arguments for Doom, such as (\"-warp\" \"1\" \"1\" \"-skill\" \"3\")."
  :type '(repeat string)
  :group 'romacs-doom)

;;;; Finding the program and a WAD

(defun romacs-doom--find-program ()
  "The romacs-game-doom program to run, or nil when there is none."
  (if romacs-doom-program
      (and (file-executable-p romacs-doom-program) romacs-doom-program)
    (or (executable-find "romacs-game-doom")
        (seq-find #'file-executable-p
                  (list (expand-file-name "romacs-game-doom" romacs-doom--here)
                        (expand-file-name "../romacs-game-doom" romacs-doom--here))))))

(defun romacs-doom--find-wad ()
  "The IWAD to play, or nil when none is found."
  (if romacs-doom-wad
      (and (file-readable-p romacs-doom-wad) (expand-file-name romacs-doom-wad))
    (let (found)
      (dolist (dir (cons romacs-doom-data-directory romacs-doom-wad-directories))
        (dolist (name romacs-doom-wad-names)
          (let ((file (expand-file-name name dir)))
            (when (and (not found) (file-readable-p file))
              (setq found file)))))
      found)))

(defun romacs-doom--missing (what)
  "Signal that WHAT, `program' or `wad', is missing, saying how to get it."
  (user-error
   "%s"
   (pcase what
     ('program
      "romacs-game-doom not found: build it (`make install' in its repository) \
or set `romacs-doom-program'")
     ('wad
      (format "No Doom IWAD found: run `make fetch-freedoom' in the \
romacs-game-doom repository, put a WAD in %s, or set `romacs-doom-wad'"
              romacs-doom-data-directory)))))

;;;; Romacs surfaces
;;
;; The only calls into Romacs's external surface machinery
;; (crates/romacs-vm/src/prims/surface.rs):
;;   (romacs-surface-connect-stream PATH) => STREAM: connect to the
;;     surface-frames producer listening on PATH; Romacs acks its paints.
;;   (romacs-surface-bind STREAM PRODUCER) => a fresh surface ID that
;;     PRODUCER's paints on STREAM draw as, or nil without a display.
;;   (romacs-surface-detach-stream STREAM): close STREAM.
;;   (romacs-surface-destroy ID): free surface ID, unbinding its producer.
;;   (romacs-surface-capture-pointer ID): ask for the pointer, locked and
;;     hidden, its motion relative; the answer comes as a `capture' event.
;;   (romacs-surface-release-pointer): give it back.
;; and the buffer-local input functions of lisp/vm/keyboard.el:
;;   `romacs-key-edge-function', called (CODE PRESSED REPEAT MODIFIERS),
;;     CODE `reset' when every key was let go;
;;   `romacs-surface-pointer-function', called (ID KIND U V DATA MODIFIERS).

(declare-function romacs-surface-connect-stream "crates/romacs-vm/src/prims/surface.rs" (path))
(declare-function romacs-surface-bind "crates/romacs-vm/src/prims/surface.rs" (stream producer))
(declare-function romacs-surface-detach-stream "crates/romacs-vm/src/prims/surface.rs" (stream))
(declare-function romacs-surface-destroy "crates/romacs-vm/src/prims/surface.rs" (id))
(declare-function romacs-surface-capture-pointer "crates/romacs-vm/src/prims/surface.rs" (id))
(declare-function romacs-surface-release-pointer "crates/romacs-vm/src/prims/surface.rs" ())
(declare-function romacs-surface-view-toggle-fullscreen "romacs-surface" ())
(defvar romacs-key-edge-function)
(defvar romacs-surface-pointer-function)

(defconst romacs-doom--producer 1
  "The producer id romacs-game-doom paints as.")

(defun romacs-doom--surfaces-available-p ()
  "Whether this Romacs can show the game and give it keys and the mouse."
  (and (fboundp 'romacs-surface-connect-stream)
       (fboundp 'romacs-surface-bind)
       (fboundp 'romacs-surface-detach-stream)
       (fboundp 'romacs-surface-destroy)
       (fboundp 'romacs-surface-capture-pointer)
       (fboundp 'romacs-surface-release-pointer)
       (fboundp 'romacs-surface-view-mode)
       (boundp 'romacs-key-edge-function)
       (boundp 'romacs-surface-pointer-function)))

(defun romacs-doom--surface-open (path)
  "Connect to the frames on PATH; return (STREAM . SURFACE-ID)."
  (let ((stream (romacs-surface-connect-stream path)))
    (condition-case err
        (cons stream (or (romacs-surface-bind stream romacs-doom--producer)
                         (error "No display to show the game on")))
      (error (romacs-surface-detach-stream stream)
             (signal (car err) (cdr err))))))

(defun romacs-doom--surface-close (stream surface)
  "Free SURFACE and close STREAM, either of which may be nil."
  (when surface (ignore-errors (romacs-surface-destroy surface)))
  (when stream (ignore-errors (romacs-surface-detach-stream stream))))

;;;; Session state (buffer-local in a Doom buffer)

(defvar-local romacs-doom--process nil "The game's process.")
(defvar-local romacs-doom--stream nil "The frame stream, once connected.")
(defvar-local romacs-doom--surface nil "The surface showing the game.")
(defvar-local romacs-doom--socket-dir nil "The private directory of the frame socket.")
(defvar-local romacs-doom--status "starting" "What the header line says of the game.")
(defvar-local romacs-doom--wad-file nil "The IWAD being played.")
(defvar-local romacs-doom--pending "" "Control output not yet a whole line.")
(defvar-local romacs-doom--size nil
  "The surface's size, (WIDTH HEIGHT) in the frame's pixels.")
(defvar-local romacs-doom--captured nil "Whether the game has the pointer.")
(defvar-local romacs-doom--fps nil "Recent frames per second reported by the game, or nil.")
(defvar-local romacs-doom--buttons 0
  "The mouse buttons held in the game, as Doom's bits.")
(defvar-local romacs-doom--held-keys nil
  "Alist of (PHYSICAL-CODE . TARGET-CODE) for currently held physical keys.")
(defun romacs-doom--live-p (buffer)
  "Whether BUFFER is a Doom buffer whose game runs."
  (and (buffer-live-p buffer)
       (eq (buffer-local-value 'major-mode buffer) 'romacs-doom-mode)
       (process-live-p (buffer-local-value 'romacs-doom--process buffer))))

(defun romacs-doom--send (buffer message)
  "Send MESSAGE, an alist, to BUFFER's game as one NDJSON line."
  (when (romacs-doom--live-p buffer)
    (let ((process (buffer-local-value 'romacs-doom--process buffer)))
      (condition-case nil
          (process-send-string process (concat (json-serialize message) "\n"))
        (error nil)))))

(defun romacs-doom--set-status (buffer status)
  "Say STATUS in BUFFER's header line."
  (when (buffer-live-p buffer)
    (with-current-buffer buffer
      (setq romacs-doom--status status)
      (force-mode-line-update))))

;;;; Size
;;
;; The game's frames are always 640x400; Romacs scales them into the
;; surface, which fills the window's text area.  The surface is a
;; property of the buffer's one character, so when several windows show
;; the buffer it takes the smallest width and height among them: it fits
;; each, and each shows the whole picture.

(defconst romacs-doom--native-size '(640 400)
  "The size of the game's frames, and of its surface before a window gives one.")

(defun romacs-doom--graphic-p (frame)
  "Whether FRAME has pixels to show the game in, not character cells."
  (display-graphic-p frame))

(defun romacs-doom--shown-size (buffer)
  "The size BUFFER's surface should have, as `romacs-doom--size' gives it,
or nil when no window on a graphic frame shows BUFFER."
  (when-let* ((windows (seq-filter (lambda (window)
                                     (romacs-doom--graphic-p (window-frame window)))
                                   (get-buffer-window-list buffer nil t))))
    (list (apply #'min (mapcar (lambda (window) (window-body-width window t)) windows))
          (apply #'min (mapcar (lambda (window) (window-body-height window t)) windows)))))

(defun romacs-doom--display ()
  "The current buffer's surface display spec, at `romacs-doom--size'."
  (list 'surface :id romacs-doom--surface
        :width (nth 0 romacs-doom--size) :height (nth 1 romacs-doom--size)
        :fit 'contain :aspect romacs-doom-aspect :filter 'nearest))

(defun romacs-doom--draw ()
  "Make the current buffer's text the game's surface."
  (let ((inhibit-read-only t))
    (erase-buffer)
    (insert (propertize " " 'face '(:background "#000000")
                        'display (romacs-doom--display)))
    (goto-char (point-min))))

(defun romacs-doom--fit (buffer)
  "Size BUFFER's surface to the windows showing it, if that changed."
  (with-current-buffer buffer
    (when-let* ((romacs-doom--surface)
                (size (romacs-doom--shown-size buffer))
                ((not (equal size romacs-doom--size))))
      (setq romacs-doom--size size)
      (romacs-doom--draw))))

;;;; Focus
;;
;; A game hears releases only while its window is selected: when that
;; window is deselected or shows another buffer, every key and button
;; held in the game is let go, and the pointer given back.

(defvar romacs-doom--focused nil
  "The Doom buffer whose game last had the keyboard, or nil.")

(defun romacs-doom--track-focus ()
  "Let go of what a game that lost the keyboard held."
  (let* ((shown (window-buffer (selected-window)))
         (target (and (romacs-doom--live-p shown) shown)))
    (unless (eq target romacs-doom--focused)
      (when (buffer-live-p romacs-doom--focused)
        (romacs-doom--uncapture romacs-doom--focused)
        (romacs-doom--let-go romacs-doom--focused))
      (setq romacs-doom--focused target))))

(defun romacs-doom--windows-changed (&rest _)
  "Follow a change of windows: a game losing the keyboard, a surface
whose windows changed size.  For the window change functions."
  (romacs-doom--track-focus)
  (dolist (buffer (buffer-list))
    (when (eq (buffer-local-value 'major-mode buffer) 'romacs-doom-mode)
      (romacs-doom--fit buffer))))

(defconst romacs-doom--window-hooks
  '(window-buffer-change-functions window-selection-change-functions
    window-size-change-functions)
  "The hooks `romacs-doom--windows-changed' is on while a Doom buffer lives.")

(defun romacs-doom--hook-windows (on)
  "Put `romacs-doom--windows-changed' on the window hooks if ON, else off."
  (dolist (hook romacs-doom--window-hooks)
    (if on
        (add-hook hook #'romacs-doom--windows-changed)
      (remove-hook hook #'romacs-doom--windows-changed))))

;;;; Keys

(defun romacs-doom--remap-match-p (spec code modifiers)
  "Whether remap SPEC matches physical key CODE with MODIFIERS held."
  (cond ((stringp spec) (equal spec code))
        ((consp spec)
         (and (equal (car (last spec)) code)
              (seq-every-p (lambda (mod) (memq mod modifiers)) (butlast spec))))))

(defun romacs-doom--lookup-remap (code modifiers remaps)
  "First (SPEC . TARGET) in REMAPS matching CODE and MODIFIERS, or nil."
  (seq-find (lambda (entry) (romacs-doom--remap-match-p (car entry) code modifiers))
            remaps))

(defun romacs-doom--target-held-p (target)
  "Whether any held physical key currently maps to TARGET."
  (and target (rassoc target romacs-doom--held-keys)))

(defun romacs-doom--translate-key (buffer code pressed repeat modifiers)
  "Translate physical key edge CODE for BUFFER via `romacs-doom-key-remaps'.
Tracks every held physical key in `romacs-doom--held-keys' so a shared
target stays down until its last physical holder releases, and returns
nil when an edge is suppressed."
  (with-current-buffer buffer
    (cond
     ((eq code 'reset) (setq romacs-doom--held-keys nil) 'reset)
     ((not (stringp code)) nil)
     ((and pressed repeat)
      (if-let* ((held (assoc code romacs-doom--held-keys))) (cdr held) code))
     (pressed
      (setq romacs-doom--held-keys (assoc-delete-all code romacs-doom--held-keys))
      (let* ((match (romacs-doom--lookup-remap code modifiers romacs-doom-key-remaps))
             (target (if match (cdr match) code))
             (held (romacs-doom--target-held-p target)))
        (push (cons code target) romacs-doom--held-keys)
        (unless held target)))
     (t
      (let* ((held (assoc code romacs-doom--held-keys))
             (target (if held (cdr held) code)))
        (when held
          (setq romacs-doom--held-keys (assoc-delete-all code romacs-doom--held-keys)))
        (unless (romacs-doom--target-held-p target) target))))))

(defun romacs-doom--key-message (code pressed repeat)
  "The control message for a key edge of CODE, PRESSED and REPEAT, or nil.
CODE is a W3C key code string, or `reset' when every key was let go."
  (cond ((eq code 'reset) '((type . "reset")))
        ((stringp code)
         `((type . "key") (code . ,code)
           (pressed . ,(if pressed t :false))
           (repeat . ,(if repeat t :false))))))

(defun romacs-doom--key-edge (code pressed repeat modifiers)
  "Send the key edge of CODE, PRESSED, REPEAT and MODIFIERS to the game
shown in the selected window.  For `romacs-key-edge-function'."
  (let ((buffer (window-buffer (selected-window))))
    (when (romacs-doom--live-p buffer)
      (romacs-doom--track-focus)
      (when-let* ((translated (romacs-doom--translate-key buffer code pressed repeat modifiers))
                  (message (romacs-doom--key-message translated pressed repeat)))
        (romacs-doom--send buffer message)))))

;;;; Mouse

(defconst romacs-doom--button-bits '((1 . 1) (3 . 2) (2 . 4))
  "Doom's bit for each mouse button: the left fires, the right strafes,
the middle walks forward.")

(defun romacs-doom--mouse-message (dx dy buttons)
  "The control message for motion DX, DY with BUTTONS, Doom's bits, held."
  `((type . "mouse") (dx . ,dx) (dy . ,dy) (buttons . ,buttons)))

(defun romacs-doom--motion (dx dy)
  "Doom's motion for pointer motion DX, DY in pixels, as (DX . DY).
Doom's DY walks forward when positive; the pointer's goes down."
  (cons (* dx romacs-doom-mouse-sensitivity)
        (if romacs-doom-mouse-novert 0 (* (- dy) romacs-doom-mouse-sensitivity))))

(defun romacs-doom--let-go (buffer)
  "Release every key and button held in BUFFER's game."
  (with-current-buffer buffer
    (setq romacs-doom--buttons 0
          romacs-doom--held-keys nil))
  (romacs-doom--send buffer '((type . "reset"))))

(defun romacs-doom--set-captured (buffer captured)
  "Record whether BUFFER's game has the pointer, CAPTURED."
  (with-current-buffer buffer
    (setq romacs-doom--captured captured)
    (force-mode-line-update)))

(defun romacs-doom--uncapture (buffer)
  "Give the pointer back, if BUFFER's game has it."
  (when (buffer-local-value 'romacs-doom--captured buffer)
    (ignore-errors (romacs-surface-release-pointer))
    (romacs-doom--set-captured buffer nil)))

(defun romacs-doom--surface-buffer (surface)
  "The Doom buffer showing SURFACE, or nil."
  (if (and (derived-mode-p 'romacs-doom-mode) (eql romacs-doom--surface surface))
      (current-buffer)
    (seq-find (lambda (buffer)
                (and (eq (buffer-local-value 'major-mode buffer) 'romacs-doom-mode)
                     (eql (buffer-local-value 'romacs-doom--surface buffer) surface)))
              (buffer-list))))

(defun romacs-doom--pointer (surface kind _u _v data _modifiers)
  "Act on pointer event KIND, with DATA, over SURFACE.
Uncaptured, a left click captures the pointer.  Captured, motion and
buttons go to the game.  For `romacs-surface-pointer-function'."
  (when-let* ((buffer (romacs-doom--surface-buffer surface))
              ((romacs-doom--live-p buffer)))
    (with-current-buffer buffer
      (let ((bit (alist-get data romacs-doom--button-bits)))
        (pcase kind
          ('down
           (cond (romacs-doom--captured
                  (when bit
                    (setq romacs-doom--buttons (logior romacs-doom--buttons bit))
                    (romacs-doom--send buffer (romacs-doom--mouse-message 0 0 romacs-doom--buttons))))
                 ((eql data 1)
                  (romacs-surface-capture-pointer surface))))
          ('up
           (when (and romacs-doom--captured bit)
             (setq romacs-doom--buttons (logand romacs-doom--buttons (lognot bit)))
             (romacs-doom--send buffer (romacs-doom--mouse-message 0 0 romacs-doom--buttons))))
          ('relative
           (when romacs-doom--captured
             (let ((motion (romacs-doom--motion (car data) (cdr data))))
               (romacs-doom--send buffer (romacs-doom--mouse-message
                                          (car motion) (cdr motion) romacs-doom--buttons)))))
          ('capture
           (romacs-doom--set-captured buffer (eq data 'active))
           (unless romacs-doom--captured
             (romacs-doom--let-go buffer)))
          ('reset (romacs-doom--let-go buffer)))))))

(defconst romacs-doom--editor-keys '("C-c" "C-g" "C-x" "M-x")
  "Keys that keep their global meaning in a Doom buffer.
As `key-description' gives them.")

(defun romacs-doom--game-keys ()
  "Every key the game may use, alone and with each of Control, Meta and
Shift held, as events; less `romacs-doom--editor-keys' and C-[, which
is ESC, the prefix of every Meta key."
  (let ((modifiers '(() (control) (meta) (shift) (control meta) (control shift)
                     (meta shift) (control meta shift)))
        (bases (append (number-sequence ?\s ?~)
                       '(up down left right home end prior next insert delete
                         return kp-enter tab backspace escape
                         f1 f2 f3 f4 f5 f6 f7 f8 f9 f10 f11 f12)))
        (keys nil))
    (dolist (base bases)
      (dolist (modifier modifiers)
        (let ((event (event-convert-list (append modifier (list base)))))
          (unless (or (eq event ?\e)
                      (member (key-description (vector event)) romacs-doom--editor-keys))
            (push event keys)))))
    (append (list ?\r ?\t ?\d) keys)))

(defvar romacs-doom-mode-map
  (let ((map (make-keymap)))
    ;; Keys the game reads arrive as key edges.  As ordinary keys, alone
    ;; or chorded with the modifiers play holds (Control fires, Alt
    ;; strafes, Shift runs), they do nothing here.
    (dolist (event (romacs-doom--game-keys))
      (define-key map (vector event) #'ignore))
    (define-key map (kbd "C-c C-q") #'romacs-doom-quit)
    (define-key map (kbd "C-c C-f") #'romacs-doom-toggle-fullscreen)
    (define-key map (kbd "C-c m") #'romacs-doom-toggle-mouse-capture)
    map)
  "Keymap of `romacs-doom-mode'.")

;;;; The buffer

(defun romacs-doom--header-line ()
  "The header line of a Doom buffer."
  (let ((title (format " Doom · %s · %s%s%s  "
                       (if romacs-doom--wad-file
                           (file-name-nondirectory romacs-doom--wad-file)
                         "no WAD")
                       romacs-doom--status
                       (if romacs-doom--fps (format " · %d fps" romacs-doom--fps) "")
                       (cond ((not romacs-doom--surface) "")
                             (romacs-doom--captured " · mouse: locked")
                             (t " · click to aim")))))
    (if (fboundp 'romacs-key-hints-after)
        (romacs-key-hints-after title '((romacs-doom-quit . "quit")
                                        (romacs-doom-toggle-fullscreen . "fullscreen")
                                        (romacs-doom-toggle-mouse-capture . "mouse"))
                                'shadow)
      (concat title (substitute-command-keys
                     "\\[romacs-doom-quit] quit · \\[romacs-doom-toggle-fullscreen] fullscreen · \
\\[romacs-doom-toggle-mouse-capture] mouse")))))

(defalias 'romacs-doom--parent-mode
  (if (fboundp 'romacs-surface-view-mode) 'romacs-surface-view-mode 'special-mode)
  "The mode `romacs-doom-mode' derives from: Romacs's surface view, which
hides the cursor, fringes and scroll bars, lets a click capture the
pointer, and gives fullscreen; `special-mode' where there is none, as in
a GNU Emacs running the tests.")

(define-derived-mode romacs-doom-mode romacs-doom--parent-mode "Doom"
  "Major mode of a buffer showing Doom.
Physical key presses and releases go to the game as key edges, and a
click captures the pointer for mouselook.  C-x, M-x and C-g work as
usual.

\\{romacs-doom-mode-map}"
  (setq-local romacs-key-edge-function #'romacs-doom--key-edge)
  (setq-local romacs-surface-pointer-function #'romacs-doom--pointer)
  (setq-local header-line-format '(:eval (romacs-doom--header-line)))
  (add-hook 'kill-buffer-hook #'romacs-doom--teardown nil t)
  (add-hook 'change-major-mode-hook #'romacs-doom--teardown nil t)
  (romacs-doom--hook-windows t))

(defun romacs-doom--show (buffer)
  "Connect BUFFER's game frames and show them."
  (with-current-buffer buffer
    (let ((opened (romacs-doom--surface-open
                   (expand-file-name "frames.sock" romacs-doom--socket-dir))))
      (setq romacs-doom--stream (car opened)
            romacs-doom--surface (cdr opened)
            romacs-doom--size (or (romacs-doom--shown-size buffer) romacs-doom--native-size))
      (romacs-doom--draw)
      (romacs-doom--set-status buffer "running"))))

(defun romacs-doom--on-line (buffer line)
  "Act on control LINE from BUFFER's game."
  (when-let* ((message (ignore-errors (json-parse-string line :object-type 'alist)))
              (type (alist-get 'type message)))
    (cond
     ((equal type "ready")
      (condition-case err
          (romacs-doom--show buffer)
        (error
         (romacs-doom--set-status buffer (format "cannot show frames: %s"
                                                 (error-message-string err)))
         (romacs-doom--stop buffer))))
     ((equal type "stats")
      (let ((fps (alist-get 'fps message)))
        (when (and (numberp fps) (buffer-live-p buffer))
          (with-current-buffer buffer
            (setq romacs-doom--fps (round fps))
            (when header-line-format (force-mode-line-update)))))))))

(defun romacs-doom--filter (process output)
  "Split PROCESS's OUTPUT into control lines."
  (let ((buffer (process-get process 'romacs-doom-buffer)))
    (when (buffer-live-p buffer)
      (let ((text (concat (buffer-local-value 'romacs-doom--pending buffer) output)))
        (let ((lines (split-string text "\n")))
          (with-current-buffer buffer
            (setq romacs-doom--pending (car (last lines))))
          (dolist (line (butlast lines))
            (unless (string-empty-p line)
              (romacs-doom--on-line buffer line))))))))

(defun romacs-doom--sentinel (process _event)
  "Report the end of PROCESS and free what its buffer held.
After a failure the game's stderr is kept, in a buffer the status names."
  (unless (process-live-p process)
    (let ((buffer (process-get process 'romacs-doom-buffer))
          (code (process-exit-status process))
          (log (process-get process 'romacs-doom-stderr)))
      (when (buffer-live-p log)
        (if (zerop code)
            (kill-buffer log)
          (with-current-buffer log
            (rename-buffer "*Doom log*" t)
            (setq log (buffer-name)))))
      (when (buffer-live-p buffer)
        (romacs-doom--release buffer)
        (romacs-doom--set-status
         buffer (if (zerop code) "ended" (format "exited %d, see %s" code log)))))))

(defun romacs-doom--release (buffer)
  "Give back the pointer, and free the surface, stream and socket
directory, BUFFER's game held."
  (romacs-doom--uncapture buffer)
  (with-current-buffer buffer
    (romacs-doom--surface-close romacs-doom--stream romacs-doom--surface)
    (setq romacs-doom--stream nil
          romacs-doom--surface nil
          romacs-doom--fps nil)
    (when (and romacs-doom--socket-dir (file-directory-p romacs-doom--socket-dir))
      (ignore-errors (delete-directory romacs-doom--socket-dir t)))
    (setq romacs-doom--socket-dir nil)))

(defun romacs-doom--stop (buffer)
  "End BUFFER's game: ask it to quit, then close its stdin.
The game saves its settings and exits; one still running two seconds
later is killed."
  (with-current-buffer buffer
    (let ((process romacs-doom--process))
      (when (process-live-p process)
        (romacs-doom--send buffer '((type . "quit")))
        (ignore-errors (process-send-eof process))
        (run-at-time 2 nil (lambda ()
                             (when (process-live-p process)
                               (delete-process process))))))))

(defun romacs-doom--teardown ()
  "Free everything the current Doom buffer holds.
For `kill-buffer-hook' and `change-major-mode-hook': the game is asked to
quit and its process no longer reports to this buffer.  The window hooks
go with the last Doom buffer."
  (let ((buffer (current-buffer))
        (process romacs-doom--process))
    (romacs-doom--stop buffer)
    (when process
      (process-put process 'romacs-doom-buffer nil))
    (setq romacs-doom--process nil)
    (romacs-doom--release buffer)
    (when (eq romacs-doom--focused buffer)
      (setq romacs-doom--focused nil))
    (unless (seq-some (lambda (other)
                        (and (not (eq other buffer))
                             (eq (buffer-local-value 'major-mode other) 'romacs-doom-mode)))
                      (buffer-list))
      (romacs-doom--hook-windows nil))))

(defun romacs-doom--spawn (program wad dir stderr)
  "Run PROGRAM with WAD, its frame socket in DIR and its stderr in STDERR."
  (let ((default-directory (file-name-as-directory romacs-doom-data-directory)))
    (make-process
     :name "romacs-doom"
     :command `(,program "--frame-socket" ,(expand-file-name "frames.sock" dir)
                         "-iwad" ,wad ,@romacs-doom-extra-arguments)
     :connection-type 'pipe
     :coding 'utf-8-unix
     :noquery t
     :stderr stderr
     :filter #'romacs-doom--filter
     :sentinel #'romacs-doom--sentinel)))

(defun romacs-doom--start (buffer program wad)
  "Run PROGRAM with WAD for BUFFER, which shows it once it is ready.
A program that cannot start leaves neither its socket directory nor its
stderr buffer behind."
  (with-current-buffer buffer
    (let* ((temporary-file-directory
            (file-name-as-directory (or (getenv "XDG_RUNTIME_DIR") temporary-file-directory)))
           (dir (make-temp-file "romacs-doom-" t))
           (stderr (generate-new-buffer " *romacs-doom stderr*" t)))
      (set-file-modes dir #o700)
      (setq romacs-doom--socket-dir dir
            romacs-doom--wad-file wad
            romacs-doom--pending "")
      (condition-case err
          (let ((process (romacs-doom--spawn program wad dir stderr)))
            (process-put process 'romacs-doom-buffer buffer)
            (process-put process 'romacs-doom-stderr stderr)
            (setq romacs-doom--process process))
        (error
         (when-let* ((pipe (get-buffer-process stderr)))
           (delete-process pipe))
         (kill-buffer stderr)
         (romacs-doom--release buffer)
         (romacs-doom--set-status buffer (format "cannot start: %s" (error-message-string err)))
         (signal (car err) (cdr err)))))))

;;;; Fullscreen

(defun romacs-doom-toggle-fullscreen ()
  "Show the game alone, edge to edge, or put things back.
As `romacs-surface-view-toggle-fullscreen' does, the surface then fitted
to its window at once."
  (interactive nil romacs-doom-mode)
  (romacs-surface-view-toggle-fullscreen)
  (romacs-doom--fit (current-buffer)))

(defun romacs-doom-toggle-mouse-capture ()
  "Capture the pointer for mouselook, or give it back.
Captured, the pointer is hidden and held: its motion turns the view,
the left button fires and the right strafes.  A left click on the game
captures it too."
  (interactive nil romacs-doom-mode)
  (let ((buffer (current-buffer)))
    (cond (romacs-doom--captured
           (romacs-doom--uncapture buffer)
           (romacs-doom--let-go buffer))
          ((romacs-doom--live-p buffer)
           (romacs-surface-capture-pointer romacs-doom--surface))
          (t (user-error "No game is running here")))))

;;;; Commands

;;;###autoload
(defun romacs-doom (&optional wad)
  "Play Doom in a buffer, with the IWAD file WAD.
WAD defaults to `romacs-doom-wad' or the first IWAD found; with a
prefix argument, ask for it.  A new game starts fullscreen when
`romacs-doom-start-fullscreen' says so."
  (interactive
   (list (and current-prefix-arg
              (read-file-name "IWAD: " romacs-doom-data-directory nil t))))
  (unless (romacs-doom--surfaces-available-p)
    (user-error "This Romacs lacks the surface view, pointer capture or \
buffer-local input functions romacs-doom needs; use a newer Romacs"))
  (let ((program (or (romacs-doom--find-program) (romacs-doom--missing 'program)))
        (wad (or (and wad (expand-file-name wad))
                 (romacs-doom--find-wad)
                 (romacs-doom--missing 'wad)))
        (buffer (get-buffer-create "*Doom*")))
    (make-directory romacs-doom-data-directory t)
    (pop-to-buffer-same-window buffer)
    (unless (romacs-doom--live-p buffer)
      (with-current-buffer buffer
        (romacs-doom-mode)
        (let ((inhibit-read-only t))
          (erase-buffer))
        (romacs-doom--start buffer program wad)
        (when romacs-doom-start-fullscreen
          (romacs-doom-toggle-fullscreen))))))

;;;###autoload
(defun romacs-doom-fullscreen (&optional wad)
  "Play Doom, a new game starting fullscreen, as `romacs-doom' does with
the IWAD file WAD."
  (interactive
   (list (and current-prefix-arg
              (read-file-name "IWAD: " romacs-doom-data-directory nil t))))
  (let ((romacs-doom-start-fullscreen t))
    (romacs-doom wad)))

(defun romacs-doom-quit ()
  "End the game in the current buffer and kill the buffer."
  (interactive nil romacs-doom-mode)
  (kill-buffer (current-buffer)))

(provide 'romacs-doom)
;;; romacs-doom.el ends here
