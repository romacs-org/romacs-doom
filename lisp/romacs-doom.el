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
;;   sealed memfd holding two frame slots, then paints a slot per frame;
;;   Romacs acknowledges each paint.  Lisp only connects the socket to a
;;   surface (`romacs-surface-connect-stream', `romacs-surface-bind') and
;;   shows that surface with a `(surface :id ID ...)' display property.
;;   No pixel passes through Lisp.
;;
;; - Control: NDJSON on the program's stdin and stdout.  It prints one
;;   ready line, then reads key edges:
;;     {"type":"key","code":"KeyW","pressed":true,"repeat":false}
;;     {"type":"reset"}   release every held key (focus lost)
;;     {"type":"resize","width":W,"height":H}   in device pixels
;;     {"type":"quit"}
;;
;; Romacs draws a surface's pixels 1:1 in device pixels, so the game is
;; told the size of its window in device pixels, whenever that changes,
;; and fits its picture into it: centred, its shape kept, black around.
;;
;; In a Doom buffer `romacs-key-edge-events' is on, so Romacs reports
;; physical key presses and releases (W3C key codes) as `romacs-key-edge'
;; events on `special-event-map'; they go to the game, which needs
;; releases to stop walking.  Every key the game may use, alone or with
;; Control, Meta or Shift held (fire, strafe, run), is bound to `ignore'
;; in the buffer, so playing neither edits, searches, sets the mark nor
;; beeps; C-x, M-x and C-g work as everywhere, C-c C-f toggles
;; fullscreen and C-c C-q ends the game.
;;
;; Doom needs an IWAD.  Freedoom is free: `make fetch-freedoom' in the
;; romacs-game-doom repository puts freedoom1.wad where
;; `romacs-doom-wad' looks.

;;; Code:

(require 'seq)
(require 'subr-x)
(require 'romacs-key-hint nil t)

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
  (expand-file-name "romacs-game-doom"
                    (or (getenv "XDG_DATA_HOME") (expand-file-name "~/.local/share")))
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
  "Whether `romacs-doom' starts the game fullscreen.
\\[romacs-doom-toggle-fullscreen] in the game toggles it."
  :type 'boolean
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

(declare-function romacs-surface-connect-stream "crates/romacs-vm/src/prims/surface.rs" (path))
(declare-function romacs-surface-bind "crates/romacs-vm/src/prims/surface.rs" (stream producer))
(declare-function romacs-surface-detach-stream "crates/romacs-vm/src/prims/surface.rs" (stream))
(declare-function romacs-surface-destroy "crates/romacs-vm/src/prims/surface.rs" (id))
(declare-function romacs-device-scale "crates/romacs-vm/src/prims/graphics.rs" (&optional frame))

(defconst romacs-doom--producer 1
  "The producer id romacs-game-doom paints as.")

(defun romacs-doom--surfaces-available-p ()
  "Whether this Romacs can show external surface streams."
  (and (fboundp 'romacs-surface-connect-stream)
       (fboundp 'romacs-surface-bind)
       (fboundp 'romacs-surface-detach-stream)
       (fboundp 'romacs-surface-destroy)
       (boundp 'romacs-key-edge-events)))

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
  "The game's size, (DEVICE-WIDTH DEVICE-HEIGHT WIDTH HEIGHT): the frames
in device pixels, and the surface they show on in the frame's pixels.")
(defvar-local romacs-doom--fullscreen nil
  "While fullscreen, what to restore: (WINDOW-CONFIGURATION FRAME
FULLSCREEN LOCALS), FULLSCREEN the frame's parameter before, LOCALS as
`romacs-doom--save-locals' gives them.")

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
;; The game paints at the size of its window's body in device pixels,
;; within the bounds frames.c holds a size to (`frames_clamp_size'): an
;; edge of 64 to 8192 pixels, two frames in romacs-record's 64 MiB region.

(defconst romacs-doom--min-edge 64 "The smallest edge of the game's frames.")
(defconst romacs-doom--max-edge 8192 "The largest edge of the game's frames.")
(defconst romacs-doom--max-pixels (/ (ash 64 20) 8)
  "The most pixels in one of the game's frames: two BGRA8 frames in 64 MiB.")

(defconst romacs-doom--fit-delay 0.05
  "Seconds a window's size must settle before the game takes it.")

(defun romacs-doom--clamp-size (width height)
  "WIDTH x HEIGHT within the game's bounds, as (WIDTH HEIGHT).
Each edge is kept in `romacs-doom--min-edge'..`romacs-doom--max-edge';
past `romacs-doom--max-pixels' both shrink by one factor.  The same as
frames.c's `frames_clamp_size'."
  (let ((w (min (max width romacs-doom--min-edge) romacs-doom--max-edge))
        (h (min (max height romacs-doom--min-edge) romacs-doom--max-edge)))
    (when (> (* w h) romacs-doom--max-pixels)
      (let ((f (sqrt (/ (float romacs-doom--max-pixels) (* (float w) h)))))
        (setq w (floor (* w f))
              h (floor (* h f)))
        (while (> (* w h) romacs-doom--max-pixels)
          (setq w (1- w)))))
    (list w h)))

(defun romacs-doom--fit-size (width height scale)
  "The game's size for a body WIDTH x HEIGHT frame pixels at SCALE device
pixels each, as `romacs-doom--size' gives it.  The surface is the body,
unless the frames had to be smaller: then it is theirs."
  (let* ((device (list (max 1 (round (* width scale))) (max 1 (round (* height scale)))))
         (frames (apply #'romacs-doom--clamp-size device)))
    (append frames
            (if (equal frames device)
                (list width height)
              (list (round (/ (car frames) scale)) (round (/ (cadr frames) scale)))))))

(defun romacs-doom--graphic-p (frame)
  "Whether FRAME has pixels to fit and a screen to fill: a text frame's
pixels are character cells, and it is as large as its terminal."
  (display-graphic-p frame))

(defun romacs-doom--scale (window)
  "Device pixels per frame pixel on WINDOW's frame."
  (if (fboundp 'romacs-device-scale) (romacs-device-scale (window-frame window)) 1.0))

(defun romacs-doom--windows (buffer)
  "All live windows on graphic frames showing BUFFER."
  (seq-filter (lambda (window)
                (romacs-doom--graphic-p (window-frame window)))
              (get-buffer-window-list buffer nil t)))

(defun romacs-doom--draw ()
  "Make the current buffer's text the game's surface, at its size."
  (let ((inhibit-read-only t))
    (erase-buffer)
    (insert (propertize " " 'display
                        (list 'surface :id romacs-doom--surface
                              :width (nth 2 romacs-doom--size)
                              :height (nth 3 romacs-doom--size))))
    (goto-char (point-min))))

(defun romacs-doom--body-size (window)
  "WINDOW's text area, (WIDTH HEIGHT) in the frame's pixels, at least 32 each.
The width leaves a column for the line's end: a line that fills it is
truncated, and shows only the truncation glyph."
  (list (max 32 (- (window-body-width window t) (frame-char-width (window-frame window))))
        (max 32 (window-body-height window t))))

(defun romacs-doom--wanted-size (buffer)
  "The size BUFFER's game should have now, as `romacs-doom--size' gives
it, or nil when it has no surface or no window on a graphic frame
\(`romacs-doom--graphic-p') to take a size from.
When several windows show BUFFER, the smallest width and height among
them is used so none truncates the shared surface to `$'."
  (with-current-buffer buffer
    (when-let* ((romacs-doom--surface)
                (windows (romacs-doom--windows buffer)))
      (let* ((sizes (mapcar #'romacs-doom--body-size windows))
             (width (apply #'min (mapcar #'car sizes)))
             (height (apply #'min (mapcar #'cadr sizes)))
             (scale (apply #'max (mapcar #'romacs-doom--scale windows))))
        (romacs-doom--fit-size width height scale)))))

(defun romacs-doom--stale-p (buffer)
  "Whether BUFFER's game runs at a size other than the one it should have."
  (and (romacs-doom--live-p buffer)
       (let ((size (romacs-doom--wanted-size buffer)))
         (and size (not (equal size (buffer-local-value 'romacs-doom--size buffer)))))))

(defun romacs-doom--fit (buffer)
  "Size BUFFER's game to the window showing it, if that changed."
  (with-current-buffer buffer
    (when-let* ((size (romacs-doom--wanted-size buffer))
                ((not (equal size romacs-doom--size))))
      (setq romacs-doom--size size)
      (romacs-doom--send buffer `((type . "resize") (width . ,(nth 0 size))
                                  (height . ,(nth 1 size))))
      (romacs-doom--draw))))

(defvar romacs-doom--fit-timer nil
  "The timer that fits the games to their windows, once sizes settle.")

(defun romacs-doom--fit-all ()
  "Fit every running game to its window."
  (setq romacs-doom--fit-timer nil)
  (dolist (buffer (buffer-list))
    (when (romacs-doom--live-p buffer)
      (romacs-doom--fit buffer))))

(defun romacs-doom--schedule-fit (&rest _)
  "Fit the games to their windows `romacs-doom--fit-delay' from now, when
one runs at a size other than its window's.
For the window change functions and `after-focus-change-function': a
drag or a frame going fullscreen resizes many times, selecting another
window showing a game may change the size it takes, and a frame moved
to another monitor may change its scale."
  (when (and (not (timerp romacs-doom--fit-timer))
             (seq-some #'romacs-doom--stale-p (buffer-list)))
    (setq romacs-doom--fit-timer
          (run-at-time romacs-doom--fit-delay nil #'romacs-doom--fit-all))))

;;;; Keys

(defun romacs-doom--edge-message (event)
  "The control message for key-edge EVENT, or nil when it carries none.
EVENT is (romacs-key-edge CODE PRESSED REPEAT MODS), or
\(romacs-key-edge reset) when the keyboard focus left."
  (pcase (cdr-safe event)
    (`(reset . ,_) '((type . "reset")))
    (`(,(and (pred stringp) code) ,pressed ,repeat . ,_)
     `((type . "key") (code . ,code)
       (pressed . ,(if pressed t :false))
       (repeat . ,(if repeat t :false))))))

(defvar romacs-doom--previous-key-edge-handler nil
  "What `special-event-map' bound `romacs-key-edge' to before Doom did.
Key edges no game takes go to it, and it is bound again when the last
Doom buffer goes.")

(defvar romacs-doom--focused nil
  "The Doom buffer whose game last had the keyboard, or nil.")

(defun romacs-doom--delegate (event)
  "Give key-edge EVENT to the handler Doom's replaced, if there is one."
  (let ((previous romacs-doom--previous-key-edge-handler))
    (when (commandp previous)
      (let ((last-input-event event))
        (call-interactively previous nil (vector event))))))

(defun romacs-doom-key-edge (event)
  "Send key-edge EVENT to the game shown in the selected window.
When no game is shown there, EVENT goes to the handler that was bound
before Doom's."
  (interactive "e")
  (let ((buffer (window-buffer (selected-window))))
    (if (not (romacs-doom--live-p buffer))
        (romacs-doom--delegate event)
      (romacs-doom--track-focus)
      (when-let* ((message (romacs-doom--edge-message event)))
        (romacs-doom--send buffer message)))))

(defun romacs-doom--track-focus (&rest _)
  "Release the keys held in a game that lost the keyboard.
It lost it when its window was deselected or came to show another
buffer: the game then hears no more releases, so nothing may stay held."
  (let* ((shown (window-buffer (selected-window)))
         (target (and (romacs-doom--live-p shown) shown)))
    (unless (eq target romacs-doom--focused)
      (when romacs-doom--focused
        (romacs-doom--send romacs-doom--focused '((type . "reset"))))
      (setq romacs-doom--focused target))))

(defun romacs-doom--focus-changed ()
  "Release the keys held in the focused game when the frame loses focus.
A frame focused again may be on a monitor of another scale: fit the
games to it."
  (unless (frame-focus-state)
    (when romacs-doom--focused
      (romacs-doom--send romacs-doom--focused '((type . "reset"))))
    (setq romacs-doom--focused nil))
  (romacs-doom--schedule-fit))

(defun romacs-doom--install-handlers ()
  "Route key edges and the loss of the keyboard to running games."
  (let ((current (lookup-key special-event-map [romacs-key-edge])))
    (unless (eq current #'romacs-doom-key-edge)
      (setq romacs-doom--previous-key-edge-handler current)
      (define-key special-event-map [romacs-key-edge] #'romacs-doom-key-edge)))
  (add-hook 'window-buffer-change-functions #'romacs-doom--track-focus)
  (add-hook 'window-selection-change-functions #'romacs-doom--track-focus)
  (add-hook 'window-buffer-change-functions #'romacs-doom--schedule-fit)
  (add-hook 'window-selection-change-functions #'romacs-doom--schedule-fit)
  (add-hook 'window-size-change-functions #'romacs-doom--schedule-fit)
  (add-function :after after-focus-change-function #'romacs-doom--focus-changed))

(defun romacs-doom--uninstall-handlers ()
  "Undo `romacs-doom--install-handlers' once no Doom buffer is left."
  (unless (seq-some (lambda (buffer)
                      (and (not (eq buffer (current-buffer)))
                           (eq (buffer-local-value 'major-mode buffer) 'romacs-doom-mode)))
                    (buffer-list))
    ;; Bind back what Doom replaced, unless another took the key since.
    (when (eq (lookup-key special-event-map [romacs-key-edge]) #'romacs-doom-key-edge)
      (define-key special-event-map [romacs-key-edge] romacs-doom--previous-key-edge-handler))
    (setq romacs-doom--previous-key-edge-handler nil
          romacs-doom--focused nil)
    (remove-hook 'window-buffer-change-functions #'romacs-doom--track-focus)
    (remove-hook 'window-selection-change-functions #'romacs-doom--track-focus)
    (remove-hook 'window-buffer-change-functions #'romacs-doom--schedule-fit)
    (remove-hook 'window-selection-change-functions #'romacs-doom--schedule-fit)
    (remove-hook 'window-size-change-functions #'romacs-doom--schedule-fit)
    (when (timerp romacs-doom--fit-timer)
      (cancel-timer romacs-doom--fit-timer))
    (setq romacs-doom--fit-timer nil)
    (remove-function after-focus-change-function #'romacs-doom--focus-changed)))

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
    map)
  "Keymap of `romacs-doom-mode'.")

;;;; The buffer

(defun romacs-doom--header-line ()
  "The header line of a Doom buffer."
  (let ((title (format " Doom · %s · %s  "
                       (if romacs-doom--wad-file
                           (file-name-nondirectory romacs-doom--wad-file)
                         "no WAD")
                       romacs-doom--status)))
    (if (fboundp 'romacs-key-hints-after)
        (romacs-key-hints-after title '((romacs-doom-quit . "quit")
                                        (romacs-doom-toggle-fullscreen . "fullscreen"))
                                'shadow)
      (concat title (substitute-command-keys
                     "\\[romacs-doom-quit] quit · \\[romacs-doom-toggle-fullscreen] fullscreen")))))

(define-derived-mode romacs-doom-mode special-mode "Doom"
  "Major mode of a buffer showing Doom.
Physical key presses and releases go to the game as key edges.  C-x,
M-x and C-g work as usual.

\\{romacs-doom-mode-map}"
  (setq-local romacs-key-edge-events t)
  ;; Nothing but the game: no cursor, fringes, scroll bars or scrolling.
  (setq-local cursor-type nil)
  (setq-local truncate-lines t)
  (setq-local auto-hscroll-mode nil)
  (setq-local scroll-margin 0)
  (setq-local display-line-numbers nil)
  (setq-local make-cursor-line-fully-visible nil)
  (setq-local left-fringe-width 0)
  (setq-local right-fringe-width 0)
  (setq-local vertical-scroll-bar nil)
  (setq-local horizontal-scroll-bar nil)
  (setq-local header-line-format '(:eval (romacs-doom--header-line)))
  (add-hook 'kill-buffer-hook #'romacs-doom--teardown nil t)
  (add-hook 'change-major-mode-hook #'romacs-doom--teardown nil t)
  (romacs-doom--install-handlers))

(defun romacs-doom--show (buffer width height)
  "Connect BUFFER's game frames, WIDTH x HEIGHT pixels, and show them."
  (with-current-buffer buffer
    (let ((opened (romacs-doom--surface-open
                   (expand-file-name "frames.sock" romacs-doom--socket-dir))))
      (setq romacs-doom--stream (car opened)
            romacs-doom--surface (cdr opened)
            romacs-doom--size (list width height width height))
      (romacs-doom--draw)
      (romacs-doom--fit buffer)
      (romacs-doom--set-status buffer "running"))))

(defun romacs-doom--on-line (buffer line)
  "Act on control LINE from BUFFER's game."
  (when-let* ((message (ignore-errors (json-parse-string line :object-type 'alist)))
              ((equal (alist-get 'type message) "ready")))
    (condition-case err
        (romacs-doom--show buffer (alist-get 'width message) (alist-get 'height message))
      (error
       (romacs-doom--set-status buffer (format "cannot show frames: %s"
                                               (error-message-string err)))
       (romacs-doom--stop buffer)))))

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
  "Free BUFFER's surface, stream and socket directory."
  (with-current-buffer buffer
    (romacs-doom--surface-close romacs-doom--stream romacs-doom--surface)
    (setq romacs-doom--stream nil
          romacs-doom--surface nil)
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
quit and its process no longer reports to this buffer."
  (let ((buffer (current-buffer))
        (process romacs-doom--process))
    (when romacs-doom--fullscreen
      (romacs-doom--leave-fullscreen))
    (romacs-doom--stop buffer)
    (when process
      (process-put process 'romacs-doom-buffer nil))
    (setq romacs-doom--process nil)
    (romacs-doom--release buffer)
    (when (eq romacs-doom--focused buffer)
      (setq romacs-doom--focused nil))
    (romacs-doom--uninstall-handlers)))

(defun romacs-doom--start (buffer program wad)
  "Run PROGRAM with WAD for BUFFER, which shows it once it is ready."
  (with-current-buffer buffer
    (let* ((temporary-file-directory
            (file-name-as-directory (or (getenv "XDG_RUNTIME_DIR") temporary-file-directory)))
           (dir (make-temp-file "romacs-doom-" t))
           (default-directory (file-name-as-directory romacs-doom-data-directory))
           (stderr (generate-new-buffer " *romacs-doom stderr*" t)))
      (set-file-modes dir #o700)
      (setq romacs-doom--socket-dir dir
            romacs-doom--wad-file wad
            romacs-doom--pending "")
      (let ((process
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
        (process-put process 'romacs-doom-buffer buffer)
        (process-put process 'romacs-doom-stderr stderr)
        (setq romacs-doom--process process)))))

;;;; Fullscreen

(defvar romacs-pane-header)

(defconst romacs-doom--fullscreen-hides
  '(header-line-format mode-line-format romacs-pane-header)
  "The buffer's chrome fullscreen hides: each set to nil while it lasts.")

(defun romacs-doom--save-locals (variables)
  "The current buffer's VARIABLES, to restore: (VARIABLE . VALUE) for one
with a local value, VARIABLE alone for one without."
  (mapcar (lambda (variable)
            (if (local-variable-p variable) (cons variable (symbol-value variable)) variable))
          variables))

(defun romacs-doom--restore-locals (saved)
  "Give the current buffer back the local values SAVED, as
`romacs-doom--save-locals' gave them."
  (dolist (entry saved)
    (if (consp entry)
        (set (make-local-variable (car entry)) (cdr entry))
      (kill-local-variable entry))))

(defun romacs-doom--enter-fullscreen ()
  "Show the current buffer's game alone, without chrome, on a fullscreen frame."
  (pop-to-buffer-same-window (current-buffer))
  (let ((frame (selected-frame)))
    (setq romacs-doom--fullscreen
          (list (current-window-configuration frame) frame (frame-parameter frame 'fullscreen)
                (romacs-doom--save-locals romacs-doom--fullscreen-hides)))
    (delete-other-windows)
    (dolist (variable romacs-doom--fullscreen-hides)
      (set (make-local-variable variable) nil))
    (when (romacs-doom--graphic-p frame)
      (set-frame-parameter frame 'fullscreen 'fullboth))
    (force-mode-line-update)
    (romacs-doom--fit (current-buffer))))

(defun romacs-doom--leave-fullscreen ()
  "Give back what `romacs-doom--enter-fullscreen' took."
  (pcase-let ((`(,configuration ,frame ,fullscreen ,locals) romacs-doom--fullscreen))
    (setq romacs-doom--fullscreen nil)
    (romacs-doom--restore-locals locals)
    (force-mode-line-update)
    (when (frame-live-p frame)
      (when (romacs-doom--graphic-p frame)
        (set-frame-parameter frame 'fullscreen fullscreen))
      (set-window-configuration configuration))))

(defun romacs-doom-toggle-fullscreen ()
  "Show the game alone, edge to edge in its frame, or put things back.
The game's window becomes the frame's only one, and its header line,
mode line and pane header go, so the game fills the whole Romacs
frame.  The frame's `fullscreen' parameter is set to `fullboth' too,
for a display that makes the frame fill the screen; where the window
manager owns that (a tiling one), its own fullscreen key does it.
Toggled again, the windows, header and frame are as they were."
  (interactive nil romacs-doom-mode)
  (if (not romacs-doom--fullscreen)
      (romacs-doom--enter-fullscreen)
    (romacs-doom--leave-fullscreen)
    ;; The header and the other windows are back: fit the game again.
    (romacs-doom--schedule-fit)))

;;;; Commands

;;;###autoload
(defun romacs-doom (&optional wad)
  "Play Doom in a buffer, with the IWAD file WAD.
WAD defaults to `romacs-doom-wad' or the first IWAD found; with a
prefix argument, ask for it.  The game starts fullscreen when
`romacs-doom-start-fullscreen' says so."
  (interactive
   (list (and current-prefix-arg
              (read-file-name "IWAD: " romacs-doom-data-directory nil t))))
  (unless (romacs-doom--surfaces-available-p)
    (user-error "This Romacs cannot show external surfaces (surface-frames); \
romacs-doom needs a newer Romacs"))
  (let ((program (or (romacs-doom--find-program) (romacs-doom--missing 'program)))
        (wad (or (and wad (expand-file-name wad))
                 (romacs-doom--find-wad)
                 (romacs-doom--missing 'wad)))
        (buffer (get-buffer-create "*Doom*")))
    (make-directory romacs-doom-data-directory t)
    (with-current-buffer buffer
      (unless (romacs-doom--live-p buffer)
        (romacs-doom-mode)
        (let ((inhibit-read-only t))
          (erase-buffer))
        (romacs-doom--start buffer program wad)))
    (pop-to-buffer-same-window buffer)
    (when (and romacs-doom-start-fullscreen
               (not (buffer-local-value 'romacs-doom--fullscreen buffer)))
      (with-current-buffer buffer
        (romacs-doom--enter-fullscreen)))))

;;;###autoload
(defun romacs-doom-fullscreen (&optional wad)
  "Play Doom fullscreen, as `romacs-doom' does with the IWAD file WAD."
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
