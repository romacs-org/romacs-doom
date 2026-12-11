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

(defmacro romacs-doom-tests--with-game (&rest body)
  "Run BODY with a game started in *Doom* against stubbed surfaces.
The real program runs in --test-pattern mode, needing no WAD."
  (declare (indent 0))
  `(let* ((_ (skip-unless (fboundp 'romacs-surface-view-mode)))
          (romacs-doom-tests--log nil)
          (data (make-temp-file "romacs-doom-data-" t))
          (romacs-doom-program romacs-doom-tests--program)
          (romacs-doom-data-directory data)
          (romacs-doom-wad null-device)
          (romacs-doom-extra-arguments '("--test-pattern"))
          (send (symbol-function 'process-send-string)))
     (cl-letf (((symbol-function 'romacs-surface-connect-stream)
                (lambda (path) (push (list 'connect path) romacs-doom-tests--log) 'stream))
               ((symbol-function 'romacs-surface-bind)
                (lambda (stream producer)
                  (push (list 'bind stream producer) romacs-doom-tests--log) 17))
               ((symbol-function 'romacs-surface-destroy)
                (lambda (id) (push (list 'destroy id) romacs-doom-tests--log) t))
               ((symbol-function 'romacs-surface-detach-stream)
                (lambda (stream) (push (list 'detach stream) romacs-doom-tests--log) t))
               ((symbol-function 'romacs-surface-capture-pointer)
                (lambda (id) (push (list 'capture id) romacs-doom-tests--log) t))
               ((symbol-function 'romacs-surface-release-pointer)
                (lambda () (push (list 'release) romacs-doom-tests--log) t))
               ((symbol-function 'process-send-string)
                (lambda (process string)
                  (let ((buffer (process-get process 'romacs-doom-buffer)))
                    (when buffer
                      (push (list 'send (buffer-name buffer) string) romacs-doom-tests--log)))
                  (funcall send process string))))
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

(ert-deftest romacs-doom-fits-its-windows ()
  "The surface fills its window's text area, no column left for a `$'.
Shown in several windows, it takes the smallest width and height so
each shows it whole; one closed, it grows to the rest.  The game is
told nothing: its frames stay 640x400."
  (let ((buffer (generate-new-buffer "*Doom fit test*"))
        (sent nil))
    (unwind-protect
        (save-window-excursion
          (delete-other-windows)
          (with-current-buffer buffer
            (romacs-doom-mode)
            (setq romacs-doom--surface 17))
          (switch-to-buffer buffer)
          (cl-letf (((symbol-function 'romacs-doom--graphic-p) #'always)
                    ((symbol-function 'romacs-doom--live-p) (lambda (b) (eq b buffer)))
                    ((symbol-function 'romacs-doom--send)
                     (lambda (_buffer message) (push message sent))))
            (let ((big (selected-window)))
              (romacs-doom--windows-changed (selected-frame))
              (should (equal (buffer-local-value 'romacs-doom--size buffer)
                             (romacs-doom-tests--body big)))
              (let ((small (split-window big -6 nil)))
                (set-window-buffer small buffer)
                (split-window big nil t)
                (romacs-doom--windows-changed (selected-frame))
                (pcase-let ((`(,bw ,bh) (romacs-doom-tests--body big))
                            (`(,sw ,sh) (romacs-doom-tests--body small)))
                  (should (< sh bh))
                  (should (< bw sw))
                  (should (equal (buffer-local-value 'romacs-doom--size buffer)
                                 (list bw sh)))
                  (with-current-buffer buffer
                    (should (equal (get-text-property (point-min) 'display)
                                   (romacs-doom--display)))
                    (should (equal (plist-get (cdr (get-text-property (point-min) 'display))
                                              :width)
                                   bw))))
                ;; Selecting another window showing it changes nothing.
                (select-window small)
                (romacs-doom--windows-changed (selected-frame))
                (should (equal (buffer-local-value 'romacs-doom--size buffer)
                               (list (car (romacs-doom-tests--body big))
                                     (cadr (romacs-doom-tests--body small)))))
                (delete-window small))
              (delete-other-windows big)
              (romacs-doom--windows-changed (selected-frame))
              (should (equal (buffer-local-value 'romacs-doom--size buffer)
                             (romacs-doom-tests--body big)))
              (should-not (seq-filter (lambda (m) (not (equal m '((type . "reset"))))) sent)))))
      (kill-buffer buffer))))

(ert-deftest romacs-doom-fullscreen ()
  "Fullscreen is the surface view's, the surface fitted to the one window
at once; toggled again, or with the buffer killed, the windows and the
frame are as they were.  The frame is a graphic one, its `fullscreen'
parameter recorded, not set."
  (skip-unless (fboundp 'romacs-surface-view-mode))
  (let* ((buffer (generate-new-buffer "*Doom fullscreen test*"))
         (frame (selected-frame))
         (parameters (list (cons frame 'maximized)))
         (real-frame-parameter (symbol-function 'frame-parameter)))
    (cl-letf (((symbol-function 'display-graphic-p) #'always)
              ((symbol-function 'frame-parameter)
               (lambda (f parameter)
                 (if (eq parameter 'fullscreen)
                     (alist-get f parameters)
                   (funcall real-frame-parameter f parameter))))
              ((symbol-function 'set-frame-parameter)
               (lambda (f parameter value)
                 (should (eq parameter 'fullscreen))
                 (setf (alist-get f parameters) value))))
      (unwind-protect
          (save-window-excursion
            (delete-other-windows)
            (with-current-buffer buffer
              (romacs-doom-mode)
              (setq romacs-doom--surface 17))
            (switch-to-buffer buffer)
            (split-window nil nil t)
            (let ((header header-line-format))
              (should (= (length (window-list)) 2))
              (romacs-doom-toggle-fullscreen)
              (should (= (length (window-list)) 1))
              (should-not header-line-format)
              (should (eq (alist-get frame parameters) 'fullboth))
              (should (equal romacs-doom--size (romacs-doom-tests--body (selected-window))))
              (romacs-doom-toggle-fullscreen)
              (should (= (length (window-list)) 2))
              (should (equal header-line-format header))
              (should (eq (alist-get frame parameters) 'maximized))
              (should (equal romacs-doom--size (romacs-doom-tests--body (selected-window))))
              ;; Killed while fullscreen: the frame and windows come back.
              (romacs-doom-toggle-fullscreen)
              (should (= (length (window-list)) 1))
              (kill-buffer buffer)
              (should (eq (alist-get frame parameters) 'maximized))
              (should (= (length (window-list)) 2))))
        (when (buffer-live-p buffer)
          (kill-buffer buffer))))))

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

(ert-deftest romacs-doom-mouselook ()
  "A click captures the pointer, without firing; captured, motion turns
and the buttons fire and strafe; a reset, the capture lost, the window
left or the buffer killed let every button go and give the pointer back."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (romacs-doom-tests--with-game
    (let ((romacs-doom-mouse-sensitivity 3.0)
          (romacs-doom-mouse-novert t)
          (pointer (buffer-local-value 'romacs-surface-pointer-function (get-buffer "*Doom*")))
          (sent (lambda () (length (romacs-doom-tests--sent "*Doom*")))))
      (set-window-buffer (selected-window) "*Doom*")
      (with-current-buffer "*Doom*"
        ;; Uncaptured: motion and the right button do nothing; a left
        ;; click asks for the pointer, and is not a shot.
        (let ((before (funcall sent)))
          (funcall pointer 17 'relative 0.5 0.5 '(4.0 . 0.0) nil)
          (funcall pointer 17 'down 0.5 0.5 3 nil)
          (funcall pointer 17 'down 0.5 0.5 1 nil)
          (funcall pointer 17 'up 0.5 0.5 1 nil)
          (should (= (funcall sent) before)))
        (should (romacs-doom-tests--seen '(capture 17)))
        (should-not romacs-doom--captured)
        (funcall pointer 17 'capture nil nil 'active nil)
        (should romacs-doom--captured)
        (should (string-match-p "mouse: locked" (romacs-doom--header-line)))
        ;; Motion, scaled; up and down does nothing.
        (funcall pointer 17 'relative nil nil '(2.0 . 5.0) nil)
        (should (equal (romacs-doom-tests--last-sent)
                       "{\"type\":\"mouse\",\"dx\":6.0,\"dy\":0,\"buttons\":0}\n"))
        ;; Buttons: left fires (bit 1), right strafes (2), middle walks (4).
        (dolist (step '((down 1 1) (down 3 3) (up 1 2) (down 2 6)))
          (funcall pointer 17 (nth 0 step) nil nil (nth 1 step) nil)
          (should (equal (romacs-doom-tests--last-sent)
                         (format "{\"type\":\"mouse\",\"dx\":0,\"dy\":0,\"buttons\":%d}\n"
                                 (nth 2 step)))))
        ;; A button Doom has no bit for sends nothing.
        (let ((before (funcall sent)))
          (funcall pointer 17 'down nil nil 5 nil)
          (should (= (funcall sent) before)))
        ;; Held buttons ride along with motion.
        (funcall pointer 17 'relative nil nil '(-1.0 . 0.0) nil)
        (should (equal (romacs-doom-tests--last-sent)
                       "{\"type\":\"mouse\",\"dx\":-3.0,\"dy\":0,\"buttons\":6}\n"))
        ;; A reset lets every button go.
        (funcall pointer 17 'reset nil nil 'focus-lost nil)
        (should (equal (romacs-doom-tests--last-sent) "{\"type\":\"reset\"}\n"))
        (should (= romacs-doom--buttons 0))
        ;; The capture lost: buttons let go, motion no longer sent.
        (funcall pointer 17 'down nil nil 1 nil)
        (funcall pointer 17 'capture nil nil 'released nil)
        (should-not romacs-doom--captured)
        (should (equal (romacs-doom-tests--last-sent) "{\"type\":\"reset\"}\n"))
        (let ((before (funcall sent)))
          (funcall pointer 17 'relative nil nil '(9.0 . 0.0) nil)
          (should (= (funcall sent) before)))
        ;; A failed capture leaves it uncaptured.
        (funcall pointer 17 'capture nil nil '(failed "no pointer lock") nil)
        (should-not romacs-doom--captured)
        ;; Another surface's events are not this game's.
        (funcall pointer 17 'capture nil nil 'active nil)
        (let ((before (funcall sent)))
          (funcall pointer 99 'relative nil nil '(9.0 . 0.0) nil)
          (should (= (funcall sent) before)))
        ;; C-c m gives the pointer back.
        (setq romacs-doom-tests--log (cl-remove '(release) romacs-doom-tests--log :test #'equal))
        (romacs-doom-toggle-mouse-capture)
        (should (romacs-doom-tests--seen '(release)))
        (should-not romacs-doom--captured)
        (should (equal (romacs-doom-tests--last-sent) "{\"type\":\"reset\"}\n"))
        ;; ...and takes it again.
        (setq romacs-doom-tests--log (cl-remove '(capture 17) romacs-doom-tests--log :test #'equal))
        (romacs-doom-toggle-mouse-capture)
        (should (romacs-doom-tests--seen '(capture 17)))
        (funcall pointer 17 'capture nil nil 'active nil))
      ;; The window shows another buffer: the pointer goes back.
      (romacs-doom--key-edge "KeyW" t nil nil)
      (setq romacs-doom-tests--log (cl-remove '(release) romacs-doom-tests--log :test #'equal))
      (with-temp-buffer
        (set-window-buffer (selected-window) (current-buffer))
        (romacs-doom--windows-changed (selected-frame)))
      (should (romacs-doom-tests--seen '(release)))
      (should-not (buffer-local-value 'romacs-doom--captured (get-buffer "*Doom*")))
      (should (equal (romacs-doom-tests--last-sent) "{\"type\":\"reset\"}\n"))
      ;; Killed while captured: the pointer goes back.
      (with-current-buffer "*Doom*"
        (funcall pointer 17 'capture nil nil 'active nil))
      (setq romacs-doom-tests--log (cl-remove '(release) romacs-doom-tests--log :test #'equal))
      (kill-buffer "*Doom*")
      (should (romacs-doom-tests--seen '(release))))))

(ert-deftest romacs-doom-needs-option-b ()
  "Without Romacs's pointer capture the game is refused, plainly."
  (cl-letf (((symbol-function 'romacs-surface-capture-pointer) nil))
    (should-not (romacs-doom--surfaces-available-p))
    (should-error (romacs-doom) :type 'user-error)))

(provide 'romacs-doom-tests)
;;; romacs-doom-tests.el ends here
