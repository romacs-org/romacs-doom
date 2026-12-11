;;; romacs-doom-tests.el --- Tests of romacs-doom.el  -*- lexical-binding: t -*-

;; SPDX-License-Identifier: GPL-2.0-or-later

;;; Commentary:

;; Run with `make test-lisp' (EMACS=romacs or a GNU Emacs).  The surface
;; and pointer functions Romacs provides are stubbed, so the game's whole
;; lifecycle is driven against the real program in --test-pattern mode,
;; with no WAD.  The input functions are called as Romacs's dispatchers
;; would call them.  Tests of what `romacs-surface-view-mode' gives (the
;; chrome, fullscreen, the game itself) need Romacs's romacs-surface.el:
;; in a GNU Emacs, `make test-lisp LISP_PATH=DIR' with it in DIR.

;;; Code:

(require 'ert)
(require 'cl-lib)
(require 'romacs-doom)

;; Where Romacs does not define them yet, as lisp/vm/keyboard.el will.
(defvar romacs-key-edge-function nil)
(defvar romacs-surface-pointer-function nil)

(defconst romacs-doom-tests--program
  (expand-file-name "../romacs-game-doom"
                    (file-name-directory (or load-file-name buffer-file-name)))
  "The program built in this checkout.")

(ert-deftest romacs-doom-key-messages ()
  (should (equal (romacs-doom--key-message "KeyW" t nil)
                 '((type . "key") (code . "KeyW") (pressed . t) (repeat . :false))))
  (should (equal (romacs-doom--key-message "Space" nil t)
                 '((type . "key") (code . "Space") (pressed . :false) (repeat . t))))
  (should (equal (romacs-doom--key-message 'reset nil nil) '((type . "reset"))))
  (should-not (romacs-doom--key-message 42 t nil))
  (should (equal (json-serialize (romacs-doom--key-message "KeyA" t nil))
                 "{\"type\":\"key\",\"code\":\"KeyA\",\"pressed\":true,\"repeat\":false}")))

(ert-deftest romacs-doom-mouse-messages ()
  "Pointer motion is scaled by the sensitivity; up and down does nothing
unless `romacs-doom-mouse-novert' is nil, then up walks forward."
  (let ((romacs-doom-mouse-sensitivity 3.0)
        (romacs-doom-mouse-novert t))
    (should (equal (romacs-doom--motion 2 5) '(6.0 . 0)))
    (should (equal (romacs-doom--motion -1.5 0) '(-4.5 . 0)))
    (let ((romacs-doom-mouse-novert nil))
      (should (equal (romacs-doom--motion 0 -2) '(0.0 . 6.0))))
    (should (equal (json-serialize (romacs-doom--mouse-message 6.0 0 1))
                   "{\"type\":\"mouse\",\"dx\":6.0,\"dy\":0,\"buttons\":1}"))))

(ert-deftest romacs-doom-keymap ()
  "Play's chords do nothing; the editor's own keys still work."
  (with-temp-buffer
    (romacs-doom-mode)
    ;; Ctrl fires, Alt strafes, Shift runs: chorded with any game key,
    ;; nothing may kill, search, set the mark, take a prefix or beep.
    (dolist (key '("w" "W" "SPC" "RET" "TAB" "DEL" "<up>" "<escape>" "<f1>" "<kp-enter>"
                   "C-w" "C-s" "C-a" "C-d" "C-e" "C-f" "C-SPC" "C-@" "C-<up>" "C-<left>"
                   "C-<return>" "C-3" "C-u" "C-h" "C-S-w" "C-S-<up>"
                   "M-w" "M-d" "M-a" "M-s" "M-<up>" "M-3" "M-W" "M-:"
                   "S-<up>" "S-SPC" "C-M-w" "C-M-s" "C-M-<left>"))
      (should (equal (list key (key-binding (kbd key))) (list key #'ignore))))
    (should (eq (key-binding (kbd "C-c C-q")) #'romacs-doom-quit))
    (should (eq (key-binding (kbd "C-c C-f")) #'romacs-doom-toggle-fullscreen))
    (should (eq (key-binding (kbd "C-c m")) #'romacs-doom-toggle-mouse-capture))
    (should (keymapp (key-binding (kbd "C-x"))))
    (should (eq (key-binding (kbd "C-x b")) #'switch-to-buffer))
    (should (eq (key-binding (kbd "M-x")) #'execute-extended-command))
    (should (eq (key-binding (kbd "ESC x")) #'execute-extended-command))
    (should (eq (key-binding (kbd "C-g")) #'keyboard-quit))
    (should (local-variable-p 'romacs-key-edge-function))
    (should (eq romacs-key-edge-function #'romacs-doom--key-edge))
    (should (local-variable-p 'romacs-surface-pointer-function))
    (should (eq romacs-surface-pointer-function #'romacs-doom--pointer))))

(ert-deftest romacs-doom-chrome ()
  "The header line says the status once, with its keys; nothing else shows."
  (with-temp-buffer
    (romacs-doom-mode)
    (should-not (string-match-p "aim\\|mouse:" (romacs-doom--header-line)))
    (setq romacs-doom--status "running"
          romacs-doom--surface 17)
    (should-not mode-line-process)
    (should (equal header-line-format '(:eval (romacs-doom--header-line))))
    ;; Wide enough that `romacs-key-hints-after' drops no hint.
    (let ((header (cl-letf (((symbol-function 'window-width) (lambda (&rest _) 200)))
                    (romacs-doom--header-line))))
      (should (string-match-p "running" header))
      (should-not (string-match-p ":running" header))
      (should (string-match-p "C-c C-q quit" header))
      (should (string-match-p "C-c C-f fullscreen" header))
      (should (string-match-p "C-c m mouse" header))
      (should (string-match-p "click to aim" header)))
    (setq romacs-doom--captured t)
    (should (string-match-p "mouse: locked" (romacs-doom--header-line)))))

(ert-deftest romacs-doom-inherits-the-surface-view ()
  "Romacs's surface view hides the chrome, and a press only selects the
window, so the click that captures the pointer starts no region drag.
F stays the game's: fire, not the surface view's fullscreen."
  (skip-unless (fboundp 'romacs-surface-view-mode))
  (with-temp-buffer
    (romacs-doom-mode)
    (should (derived-mode-p 'romacs-surface-view-mode))
    (should-not cursor-type)
    (should truncate-lines)
    (should (eql left-fringe-width 0))
    (should (eql right-fringe-width 0))
    (should-not vertical-scroll-bar)
    (should (eql scroll-margin 0))
    (should (eq (key-binding [down-mouse-1]) 'romacs-surface-view-select-window))
    (should (eq (key-binding [mouse-1]) #'ignore))
    (should (eq (key-binding [drag-mouse-1]) #'ignore))
    (should (eq (key-binding "f") #'ignore))))

(ert-deftest romacs-doom-display ()
  "The surface is scaled by Romacs: contained, at Doom's shape, crisp,
on black."
  (with-temp-buffer
    (romacs-doom-mode)
    (setq romacs-doom--surface 17
          romacs-doom--size '(1200 700))
    (let ((romacs-doom-aspect 1.6))
      (romacs-doom--draw))
    (should (equal (buffer-string) " "))
    (should (equal (get-text-property (point-min) 'display)
                   '(surface :id 17 :width 1200 :height 700
                             :fit contain :aspect 1.6 :filter nearest)))
    (should (equal (get-text-property (point-min) 'face) '(:background "#000000")))
    (should (= romacs-doom-aspect (/ 4.0 3.0)))))

(ert-deftest romacs-doom-finds-a-wad ()
  (let* ((dir (make-temp-file "romacs-doom-wads-" t))
         (romacs-doom-data-directory dir)
         (romacs-doom-wad-directories nil)
         (romacs-doom-wad nil))
    (unwind-protect
        (progn
          (should-not (romacs-doom--find-wad))
          (should-error (romacs-doom--missing 'wad) :type 'user-error)
          (write-region "" nil (expand-file-name "doom2.wad" dir))
          (write-region "" nil (expand-file-name "freedoom1.wad" dir))
          (should (equal (romacs-doom--find-wad) (expand-file-name "freedoom1.wad" dir)))
          (let ((romacs-doom-wad (expand-file-name "doom2.wad" dir)))
            (should (equal (romacs-doom--find-wad) romacs-doom-wad))))
      (delete-directory dir t))))

(defun romacs-doom-tests--wait (predicate)
  "Wait up to five seconds for PREDICATE to hold."
  (let ((end (+ (float-time) 5)))
    (while (and (not (funcall predicate)) (< (float-time) end))
      (accept-process-output nil 0.05))
    (funcall predicate)))

(defvar romacs-doom-tests--log nil
  "What the stubs saw: (connect PATH), (bind STREAM PRODUCER), (destroy
ID), (detach STREAM), (capture ID), (release), and (send BUFFER-NAME
LINE) for each control line.")

(defun romacs-doom-tests--seen (entry)
  "Whether ENTRY is in `romacs-doom-tests--log'."
  (member entry romacs-doom-tests--log))

(defun romacs-doom-tests--sent (buffer-name)
  "The control lines sent to BUFFER-NAME's game, oldest first."
  (let (lines)
    (dolist (entry romacs-doom-tests--log)
      (when (and (eq (car entry) 'send) (equal (nth 1 entry) buffer-name))
        (push (nth 2 entry) lines)))
    lines))

(defun romacs-doom-tests--stub (tag value)
  "A stub that logs (TAG ARGS...) in `romacs-doom-tests--log' and gives VALUE."
  (lambda (&rest args)
    (push (cons tag args) romacs-doom-tests--log)
    value))

(defun romacs-doom-tests--stderr-buffers ()
  "The games' stderr buffers."
  (seq-filter (lambda (buffer) (string-prefix-p " *romacs-doom stderr*" (buffer-name buffer)))
              (buffer-list)))

(defun romacs-doom-tests--logging-send (send)
  "`process-send-string' as SEND does it, each line to a game logged."
  (lambda (process string)
    (when-let* ((buffer (process-get process 'romacs-doom-buffer)))
      (push (list 'send (buffer-name buffer) string) romacs-doom-tests--log))
    (funcall send process string)))

(defmacro romacs-doom-tests--with-surfaces (&rest body)
  "Run BODY with Romacs's surface and pointer functions stubbed, logged
in `romacs-doom-tests--log' with the lines sent to games."
  (declare (indent 0))
  `(progn
     (skip-unless (fboundp 'romacs-surface-view-mode))
     (let ((romacs-doom-tests--log nil))
       (cl-letf (((symbol-function 'romacs-surface-connect-stream)
                  (romacs-doom-tests--stub 'connect 'stream))
                 ((symbol-function 'romacs-surface-bind) (romacs-doom-tests--stub 'bind 17))
                 ((symbol-function 'romacs-surface-destroy) (romacs-doom-tests--stub 'destroy t))
                 ((symbol-function 'romacs-surface-detach-stream)
                  (romacs-doom-tests--stub 'detach t))
                 ((symbol-function 'romacs-surface-capture-pointer)
                  (romacs-doom-tests--stub 'capture t))
                 ((symbol-function 'romacs-surface-release-pointer)
                  (romacs-doom-tests--stub 'release t))
                 ((symbol-function 'process-send-string)
                  (romacs-doom-tests--logging-send (symbol-function 'process-send-string))))
         ,@body))))

(defmacro romacs-doom-tests--with-game (&rest body)
  "Run BODY with a game started in *Doom* against stubbed surfaces.
The real program runs in --test-pattern mode, needing no WAD."
  (declare (indent 0))
  `(romacs-doom-tests--with-surfaces
     (let* ((data (make-temp-file "romacs-doom-data-" t))
            (romacs-doom-program romacs-doom-tests--program)
            (romacs-doom-data-directory data)
            (romacs-doom-wad null-device)
            (romacs-doom-extra-arguments '("--test-pattern")))
       (unwind-protect
           (progn
             (romacs-doom)
             (should (romacs-doom-tests--wait
                      (lambda () (romacs-doom-tests--seen '(bind stream 1)))))
             ,@body)
         (when (get-buffer "*Doom*")
           (kill-buffer "*Doom*"))
         (delete-directory data t)))))

(defun romacs-doom-tests--game ()
  "The process and socket directory of the game in *Doom*."
  (with-current-buffer "*Doom*"
    (list romacs-doom--process romacs-doom--socket-dir)))

(defun romacs-doom-tests--check-freed (process socket-dir)
  "Check the game PROCESS ended cleanly and freed its surface and SOCKET-DIR."
  (should (romacs-doom-tests--seen '(destroy 17)))
  (should (romacs-doom-tests--seen '(detach stream)))
  (should-not (file-exists-p socket-dir))
  (should (romacs-doom-tests--wait (lambda () (not (process-live-p process)))))
  (should (eq (process-exit-status process) 0)))

(ert-deftest romacs-doom-lifecycle ()
  "Start the real program, show it, route keys, and clean up on kill."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (romacs-doom-tests--with-game
    (pcase-let ((`(,process ,socket-dir) (romacs-doom-tests--game)))
      (with-current-buffer "*Doom*"
        (should (process-live-p process))
        (should (romacs-doom-tests--seen
                 (list 'connect (expand-file-name "frames.sock" socket-dir))))
        ;; A batch frame shows no surface: the game's own size, scaled.
        (should (equal (get-text-property (point-min) 'display)
                       `(surface :id 17 :width 640 :height 400
                                 :fit contain :aspect ,romacs-doom-aspect :filter nearest)))
        (should (equal romacs-doom--status "running"))
        (set-window-buffer (selected-window) (current-buffer))
        (funcall romacs-key-edge-function "KeyW" t nil nil)
        (funcall romacs-key-edge-function "KeyW" nil nil '(shift))
        (funcall romacs-key-edge-function 'reset nil nil nil))
      (should (equal (romacs-doom-tests--sent "*Doom*")
                     '("{\"type\":\"key\",\"code\":\"KeyW\",\"pressed\":true,\"repeat\":false}\n"
                       "{\"type\":\"key\",\"code\":\"KeyW\",\"pressed\":false,\"repeat\":false}\n"
                       "{\"type\":\"reset\"}\n")))
      (accept-process-output nil 0.2)
      (should (process-live-p process))
      (kill-buffer "*Doom*")
      (romacs-doom-tests--check-freed process socket-dir))))

(ert-deftest romacs-doom-switching-buffers-releases-keys ()
  "DOOM-02: a game whose window shows another buffer gets a reset."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (romacs-doom-tests--with-game
    (let ((other (get-buffer-create " *romacs-doom-test other*")))
      (unwind-protect
          (progn
            (set-window-buffer (selected-window) "*Doom*")
            (romacs-doom--key-edge "KeyW" t nil nil)
            (should (memq #'romacs-doom--windows-changed
                          (default-value 'window-buffer-change-functions)))
            (set-window-buffer (selected-window) other)
            (romacs-doom--windows-changed (selected-frame))
            (should (equal (car (last (romacs-doom-tests--sent "*Doom*")))
                           "{\"type\":\"reset\"}\n"))
            ;; Edges in the other buffer no longer reach the game.
            (let ((sent (length (romacs-doom-tests--sent "*Doom*"))))
              (romacs-doom--key-edge "KeyW" nil nil nil)
              (should (= sent (length (romacs-doom-tests--sent "*Doom*"))))))
        (kill-buffer other)))))

(ert-deftest romacs-doom-mode-change-frees-the-game ()
  "DOOM-05: leaving `romacs-doom-mode' frees what the buffer held."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (romacs-doom-tests--with-game
    (pcase-let ((`(,process ,socket-dir) (romacs-doom-tests--game)))
      (with-current-buffer "*Doom*"
        (fundamental-mode))
      (romacs-doom-tests--check-freed process socket-dir)
      (dolist (hook romacs-doom--window-hooks)
        (should-not (memq #'romacs-doom--windows-changed (default-value hook)))))))

(defun romacs-doom-tests--body (window)
  "WINDOW's text area, (WIDTH HEIGHT) in pixels: the whole of it."
  (list (window-body-width window t) (window-body-height window t)))

(defmacro romacs-doom-tests--with-doom-shown (&rest body)
  "Run BODY with `buffer', a Doom buffer of surface 17 and no game,
alone in the selected window of a frame taken as graphic."
  (declare (indent 0))
  `(let ((buffer (generate-new-buffer "*Doom shown test*")))
     (unwind-protect
         (save-window-excursion
           (delete-other-windows)
           (with-current-buffer buffer
             (romacs-doom-mode)
             (setq romacs-doom--surface 17))
           (switch-to-buffer buffer)
           (cl-letf (((symbol-function 'romacs-doom--graphic-p) #'always))
             ,@body))
       (when (buffer-live-p buffer)
         (kill-buffer buffer)))))

(defun romacs-doom-tests--refit ()
  "Follow a change of windows, as redisplay would."
  (romacs-doom--windows-changed (selected-frame)))

(ert-deftest romacs-doom-fits-its-windows ()
  "The surface fills its window's text area, no column left for a `$'.
Shown in several windows, it takes the smallest width and height so
each shows it whole; the others closed, it grows to the one left."
  (romacs-doom-tests--with-doom-shown
    (let ((big (selected-window)) small)
      (romacs-doom-tests--refit)
      (should (equal (buffer-local-value 'romacs-doom--size buffer)
                     (romacs-doom-tests--body big)))
      (setq small (split-window big -6 nil))
      (split-window big nil t)
      (romacs-doom-tests--refit)
      (pcase-let ((`(,bw ,bh) (romacs-doom-tests--body big))
                  (`(,sw ,sh) (romacs-doom-tests--body small)))
        (should (and (< sh bh) (< bw sw)))
        (with-current-buffer buffer
          (should (equal romacs-doom--size (list bw sh)))
          (should (equal (get-text-property (point-min) 'display) (romacs-doom--display))))
        ;; Selecting another window showing it changes nothing.
        (select-window small)
        (romacs-doom-tests--refit)
        (should (equal (buffer-local-value 'romacs-doom--size buffer) (list bw sh))))
      (delete-other-windows big)
      (romacs-doom-tests--refit)
      (should (equal (buffer-local-value 'romacs-doom--size buffer)
                     (romacs-doom-tests--body big))))))

(defvar romacs-doom-tests--fullscreen nil
  "The `fullscreen' parameter of the frame, as the stubs keep it.")

(defmacro romacs-doom-tests--with-fullscreen-parameter (&rest body)
  "Run BODY with frames graphic, their `fullscreen' parameter kept in
`romacs-doom-tests--fullscreen', starting `maximized', not set."
  (declare (indent 0))
  `(let ((romacs-doom-tests--fullscreen 'maximized)
         (frame-parameter (symbol-function 'frame-parameter))
         (set-frame-parameter (symbol-function 'set-frame-parameter)))
     (cl-letf (((symbol-function 'display-graphic-p) #'always)
               ((symbol-function 'frame-parameter)
                (lambda (frame parameter)
                  (if (eq parameter 'fullscreen)
                      romacs-doom-tests--fullscreen
                    (funcall frame-parameter frame parameter))))
               ((symbol-function 'set-frame-parameter)
                (lambda (frame parameter value)
                  (if (eq parameter 'fullscreen)
                      (setq romacs-doom-tests--fullscreen value)
                    (funcall set-frame-parameter frame parameter value)))))
       ,@body)))

(ert-deftest romacs-doom-fullscreen ()
  "Fullscreen is the surface view's, the surface fitted to the one window
at once; toggled again, the windows, header and frame are as they were."
  (skip-unless (fboundp 'romacs-surface-view-mode))
  (romacs-doom-tests--with-fullscreen-parameter
    (romacs-doom-tests--with-doom-shown
      (split-window nil nil t)
      (let ((header header-line-format))
        (romacs-doom-toggle-fullscreen)
        (should (= (length (window-list)) 1))
        (should-not header-line-format)
        (should (eq romacs-doom-tests--fullscreen 'fullboth))
        (should (equal romacs-doom--size (romacs-doom-tests--body (selected-window))))
        (romacs-doom-toggle-fullscreen)
        (should (= (length (window-list)) 2))
        (should (equal header-line-format header))
        (should (eq romacs-doom-tests--fullscreen 'maximized))
        (should (equal romacs-doom--size (romacs-doom-tests--body (selected-window))))))))

(ert-deftest romacs-doom-killed-fullscreen ()
  "A Doom buffer killed while fullscreen puts the frame and windows back."
  (skip-unless (fboundp 'romacs-surface-view-mode))
  (romacs-doom-tests--with-fullscreen-parameter
    (romacs-doom-tests--with-doom-shown
      (split-window nil nil t)
      (romacs-doom-toggle-fullscreen)
      (should (= (length (window-list)) 1))
      (kill-buffer buffer)
      (should (eq romacs-doom-tests--fullscreen 'maximized))
      (should (= (length (window-list)) 2)))))

(ert-deftest romacs-doom-starts-fullscreen ()
  "A new game starts fullscreen when asked; quitting ends it."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (save-window-excursion
    (split-window)
    (let ((romacs-doom-start-fullscreen t))
      (romacs-doom-tests--with-game
        (with-current-buffer "*Doom*"
          (should (= (length (window-list)) 1))
          (should-not header-line-format))
        (with-current-buffer "*Doom*"
          (romacs-doom-quit))
        (should (= (length (window-list)) 2))))))

(defun romacs-doom-tests--last-sent ()
  "The last control line sent to the game in *Doom*."
  (car (last (romacs-doom-tests--sent "*Doom*"))))

(defun romacs-doom-tests--point (kind data &optional surface)
  "Give the game in *Doom* pointer event KIND with DATA, over SURFACE (17),
as Romacs does."
  (with-current-buffer "*Doom*"
    (funcall romacs-surface-pointer-function (or surface 17) kind 0.5 0.5 data nil)))

(defun romacs-doom-tests--count ()
  "How many control lines the game in *Doom* has been sent."
  (length (romacs-doom-tests--sent "*Doom*")))

(defun romacs-doom-tests--captured-p ()
  "Whether the game in *Doom* has the pointer."
  (buffer-local-value 'romacs-doom--captured (get-buffer "*Doom*")))

(defun romacs-doom-tests--forget (entry)
  "Drop ENTRY from `romacs-doom-tests--log', to see it come again."
  (setq romacs-doom-tests--log (cl-remove entry romacs-doom-tests--log :test #'equal)))

(defmacro romacs-doom-tests--with-captured-game (&rest body)
  "Run BODY with a game shown in the selected window, the pointer captured."
  (declare (indent 0))
  `(romacs-doom-tests--with-game
     (let ((romacs-doom-mouse-sensitivity 3.0)
           (romacs-doom-mouse-novert t))
       (set-window-buffer (selected-window) "*Doom*")
       (romacs-doom-tests--point 'capture 'active)
       ,@body)))

(defconst romacs-doom-tests--reset "{\"type\":\"reset\"}\n"
  "The reset line.")

(defun romacs-doom-tests--mouse-line (dx buttons)
  "The mouse line of motion DX, none up or down, and BUTTONS held."
  (format "{\"type\":\"mouse\",\"dx\":%s,\"dy\":0,\"buttons\":%d}\n" dx buttons))

(ert-deftest romacs-doom-mouse-capture ()
  "Uncaptured, the pointer does nothing but ask for the capture on a left
click, which is no shot; the capture's answer says whether it is held."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (romacs-doom-tests--with-game
    (set-window-buffer (selected-window) "*Doom*")
    (let ((before (romacs-doom-tests--count)))
      (romacs-doom-tests--point 'relative '(4.0 . 0.0))
      (romacs-doom-tests--point 'down 3)
      (romacs-doom-tests--point 'down 1)
      (romacs-doom-tests--point 'up 1)
      (should (= (romacs-doom-tests--count) before)))
    (should (romacs-doom-tests--seen '(capture 17)))
    (should-not (romacs-doom-tests--captured-p))
    (romacs-doom-tests--point 'capture 'active)
    (should (romacs-doom-tests--captured-p))
    (should (string-match-p "mouse: locked"
                            (with-current-buffer "*Doom*" (romacs-doom--header-line))))
    (romacs-doom-tests--point 'capture 'released)
    (should-not (romacs-doom-tests--captured-p))
    (should (equal (romacs-doom-tests--last-sent) romacs-doom-tests--reset))
    (romacs-doom-tests--point 'capture '(failed "no pointer lock"))
    (should-not (romacs-doom-tests--captured-p))))

(ert-deftest romacs-doom-mouse-play ()
  "Captured, motion turns, scaled, and does not walk; the left button
fires, the right strafes, the middle walks; a reset lets them all go."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (romacs-doom-tests--with-captured-game
    (romacs-doom-tests--point 'relative '(2.0 . 5.0))
    (should (equal (romacs-doom-tests--last-sent) (romacs-doom-tests--mouse-line "6.0" 0)))
    (dolist (step '((down 1 1) (down 3 3) (up 1 2) (down 2 6)))
      (romacs-doom-tests--point (nth 0 step) (nth 1 step))
      (should (equal (romacs-doom-tests--last-sent)
                     (romacs-doom-tests--mouse-line 0 (nth 2 step)))))
    ;; A button Doom has no bit for, or another surface, sends nothing.
    (let ((before (romacs-doom-tests--count)))
      (romacs-doom-tests--point 'down 5)
      (romacs-doom-tests--point 'relative '(9.0 . 0.0) 99)
      (should (= (romacs-doom-tests--count) before)))
    (romacs-doom-tests--point 'relative '(-1.0 . 0.0))
    (should (equal (romacs-doom-tests--last-sent) (romacs-doom-tests--mouse-line "-3.0" 6)))
    (romacs-doom-tests--point 'reset 'focus-lost)
    (should (equal (romacs-doom-tests--last-sent) romacs-doom-tests--reset))
    (should (= (buffer-local-value 'romacs-doom--buttons (get-buffer "*Doom*")) 0))))

(ert-deftest romacs-doom-mouse-given-back ()
  "C-c m gives the pointer back and takes it again; the window showing
another buffer, or the buffer killed, gives it back."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (romacs-doom-tests--with-captured-game
    (with-current-buffer "*Doom*"
      (romacs-doom-toggle-mouse-capture))
    (should (romacs-doom-tests--seen '(release)))
    (should-not (romacs-doom-tests--captured-p))
    (should (equal (romacs-doom-tests--last-sent) romacs-doom-tests--reset))
    (romacs-doom-tests--forget '(capture 17))
    (with-current-buffer "*Doom*"
      (romacs-doom-toggle-mouse-capture))
    (should (romacs-doom-tests--seen '(capture 17)))
    (romacs-doom-tests--point 'capture 'active)
    (romacs-doom--key-edge "KeyW" t nil nil)
    (romacs-doom-tests--forget '(release))
    (with-temp-buffer
      (set-window-buffer (selected-window) (current-buffer))
      (romacs-doom-tests--refit))
    (should (romacs-doom-tests--seen '(release)))
    (should-not (romacs-doom-tests--captured-p))
    (should (equal (romacs-doom-tests--last-sent) romacs-doom-tests--reset))
    (romacs-doom-tests--point 'capture 'active)
    (romacs-doom-tests--forget '(release))
    (kill-buffer "*Doom*")
    (should (romacs-doom-tests--seen '(release)))))

(ert-deftest romacs-doom-start-failure-frees ()
  "A program that cannot start leaves no socket directory or stderr
buffer behind, and says so."
  (romacs-doom-tests--with-surfaces
    (let* ((runtime (make-temp-file "romacs-doom-runtime-" t))
           (process-environment (cons (concat "XDG_RUNTIME_DIR=" runtime) process-environment))
           (data (make-temp-file "romacs-doom-data-" t))
           (romacs-doom-program data) ; a directory: no program runs
           (romacs-doom-data-directory data)
           (romacs-doom-wad null-device)
           (stderr (romacs-doom-tests--stderr-buffers)))
      (unwind-protect
          (progn
            (should (file-executable-p romacs-doom-program))
            (should-error (romacs-doom))
            (should-not (directory-files runtime nil "\\`romacs-doom-"))
            (should-not (cl-set-difference (romacs-doom-tests--stderr-buffers) stderr))
            (with-current-buffer "*Doom*"
              (should-not romacs-doom--socket-dir)
              (should (string-prefix-p "cannot start: " romacs-doom--status))))
        (when (get-buffer "*Doom*")
          (kill-buffer "*Doom*"))
        (delete-directory runtime t)
        (delete-directory data t)))))

(ert-deftest romacs-doom-key-remaps ()
  "Emacs C-n/C-p/C-f/C-b chords remap to arrows and release cleanly even
after Control goes up; plain keys, custom remaps, silencing and reset work."
  (with-temp-buffer
    ;; Default chords: press with control, release after control is already up.
    (should (equal (romacs-doom--translate-key (current-buffer) "KeyN" t nil '(control))
                   "ArrowDown"))
    (should (equal (romacs-doom--translate-key (current-buffer) "KeyN" t t nil)
                   "ArrowDown"))
    (should (equal (romacs-doom--translate-key (current-buffer) "KeyN" nil nil nil)
                   "ArrowDown"))
    ;; Plain n/p still pass through untouched.
    (should (equal (romacs-doom--translate-key (current-buffer) "KeyN" t nil nil) "KeyN"))
    (should (equal (romacs-doom--translate-key (current-buffer) "KeyP" t nil '(control))
                   "ArrowUp"))
    (should (equal (romacs-doom--translate-key (current-buffer) "KeyF" t nil '(control))
                   "ArrowRight"))
    (should (equal (romacs-doom--translate-key (current-buffer) "KeyB" t nil '(control))
                   "ArrowLeft"))
    ;; Reset drops active remaps so a later release does not send a stale arrow.
    (should (eq (romacs-doom--translate-key (current-buffer) 'reset nil nil nil) 'reset))
    (should (equal (romacs-doom--translate-key (current-buffer) "KeyP" nil nil nil) "KeyP"))
    ;; Custom per-key remap and nil silencing.
    (let ((romacs-doom-key-remaps '(("KeyH" . "ArrowLeft") ("ControlLeft" . nil))))
      (should (equal (romacs-doom--translate-key (current-buffer) "KeyH" t nil nil) "ArrowLeft"))
      (should (equal (romacs-doom--translate-key (current-buffer) "KeyH" nil nil nil) "ArrowLeft"))
      (should-not (romacs-doom--translate-key (current-buffer) "ControlLeft" t nil '(control)))
      (should-not (romacs-doom--translate-key (current-buffer) "ControlLeft" nil nil nil)))))

(ert-deftest romacs-doom-key-remap-shared-target ()
  "Releasing a remapped key does not release a target still held physically."
  (with-temp-buffer
    ;; Hold physical ArrowDown, press and release C-n, then release ArrowDown.
    (should (equal (romacs-doom--translate-key (current-buffer) "ArrowDown" t nil nil)
                   "ArrowDown"))
    (should-not (romacs-doom--translate-key (current-buffer) "KeyN" t nil '(control)))
    (should-not (romacs-doom--translate-key (current-buffer) "KeyN" nil nil nil))
    (should (equal (romacs-doom--translate-key (current-buffer) "ArrowDown" nil nil nil)
                   "ArrowDown"))))

(ert-deftest romacs-doom-fps-header ()
  "Stats lines update `romacs-doom--fps' and appear in the header line."
  (with-temp-buffer
    (setq-local romacs-doom--status "running"
                romacs-doom--wad-file "/tmp/freedoom1.wad"
                romacs-doom--surface 17
                header-line-format '(:eval (romacs-doom--header-line)))
    (should-not (string-match-p "fps" (romacs-doom--header-line)))
    (romacs-doom--on-line (current-buffer) "{\"type\":\"stats\",\"fps\":35}")
    (should (eql romacs-doom--fps 35))
    (should (string-match-p "35 fps" (romacs-doom--header-line)))))

(ert-deftest romacs-doom-needs-option-b ()
  "Without Romacs's pointer capture the game is refused, plainly."
  (cl-letf (((symbol-function 'romacs-surface-capture-pointer) nil))
    (should-not (romacs-doom--surfaces-available-p))
    (should-error (romacs-doom) :type 'user-error)))

(provide 'romacs-doom-tests)
;;; romacs-doom-tests.el ends here
