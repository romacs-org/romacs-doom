;;; romacs-doom-tests.el --- Tests of romacs-doom.el  -*- lexical-binding: t -*-

;; SPDX-License-Identifier: GPL-2.0-or-later

;;; Commentary:

;; Run with `make test-lisp' (EMACS=romacs or a GNU Emacs).  The surface
;; functions Romacs provides are stubbed, so the game's whole lifecycle is
;; driven against the real program in --test-pattern mode, with no WAD.

;;; Code:

(require 'ert)
(require 'cl-lib)
(require 'romacs-doom)

(defvar romacs-key-edge-events)

(defconst romacs-doom-tests--program
  (expand-file-name "../romacs-game-doom"
                    (file-name-directory (or load-file-name buffer-file-name)))
  "The program built in this checkout.")

(ert-deftest romacs-doom-edge-messages ()
  (should (equal (romacs-doom--edge-message '(romacs-key-edge "KeyW" t nil nil))
                 '((type . "key") (code . "KeyW") (pressed . t) (repeat . :false))))
  (should (equal (romacs-doom--edge-message '(romacs-key-edge "Space" nil t (shift)))
                 '((type . "key") (code . "Space") (pressed . :false) (repeat . t))))
  (should (equal (romacs-doom--edge-message '(romacs-key-edge reset))
                 '((type . "reset"))))
  (should-not (romacs-doom--edge-message '(romacs-key-edge 42 t nil nil)))
  (should-not (romacs-doom--edge-message '(romacs-key-edge)))
  (should (equal (json-serialize (romacs-doom--edge-message '(romacs-key-edge "KeyA" t nil nil)))
                 "{\"type\":\"key\",\"code\":\"KeyA\",\"pressed\":true,\"repeat\":false}")))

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
    (should (keymapp (key-binding (kbd "C-x"))))
    (should (eq (key-binding (kbd "C-x b")) #'switch-to-buffer))
    (should (eq (key-binding (kbd "M-x")) #'execute-extended-command))
    (should (eq (key-binding (kbd "ESC x")) #'execute-extended-command))
    (should (eq (key-binding (kbd "C-g")) #'keyboard-quit))
    (should romacs-key-edge-events)
    (should (eq (lookup-key special-event-map [romacs-key-edge]) #'romacs-doom-key-edge))))

(ert-deftest romacs-doom-chrome ()
  "The header line says the status once, with its keys; nothing else shows."
  (with-temp-buffer
    (romacs-doom-mode)
    (setq romacs-doom--status "running")
    (should-not mode-line-process)
    (should (equal header-line-format '(:eval (romacs-doom--header-line))))
    (let ((header (romacs-doom--header-line)))
      (should (string-match-p "running" header))
      (should-not (string-match-p ":running" header))
      (should (string-match-p "C-c C-q quit" header))
      (should (string-match-p "C-c C-f fullscreen" header)))
    (should-not cursor-type)
    (should truncate-lines)
    (should (eql left-fringe-width 0))
    (should (eql right-fringe-width 0))
    (should-not vertical-scroll-bar)
    (should (eql scroll-margin 0))))

(ert-deftest romacs-doom-sizes ()
  "The size the game is told, as frames.c bounds it."
  (should (equal (romacs-doom--clamp-size 1920 1080) '(1920 1080)))
  (should (equal (romacs-doom--clamp-size 3840 2160) '(3840 2160)))
  (should (equal (romacs-doom--clamp-size 10 0) '(64 64)))
  (should (equal (romacs-doom--clamp-size 100000 100) '(8192 100)))
  ;; The same numbers as test_protocol.c's test_clamp.
  (should (equal (romacs-doom--clamp-size 5120 2880) '(3861 2172)))
  (should (equal (romacs-doom--clamp-size 4294967295 4294967295) '(2896 2896)))
  ;; HiDPI: the frames in device pixels, the surface in the frame's.
  (should (equal (romacs-doom--fit-size 960 540 2.0) '(1920 1080 960 540)))
  (should (equal (romacs-doom--fit-size 801 500 1.25) '(1001 625 801 500)))
  ;; Too many pixels: the surface is the smaller frames' size.
  (should (equal (romacs-doom--fit-size 2560 1440 2.0) '(3861 2172 1930 1086))))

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
ID), (detach STREAM), and (send BUFFER-NAME LINE) for each control line.")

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
  `(let* ((romacs-doom-tests--log nil)
          (data (make-temp-file "romacs-doom-data-" t))
          (romacs-doom-program romacs-doom-tests--program)
          (romacs-doom-data-directory data)
          (romacs-doom-wad null-device)
          (romacs-doom-extra-arguments '("--test-pattern"))
          (romacs-key-edge-events nil)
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
        (should (equal (get-text-property (point-min) 'display)
                       '(surface :id 17 :width 640 :height 400)))
        (should (equal romacs-doom--status "running"))
        (set-window-buffer (selected-window) (current-buffer))
        (romacs-doom-key-edge '(romacs-key-edge "KeyW" t nil nil))
        (romacs-doom-key-edge '(romacs-key-edge "KeyW" nil nil nil))
        (romacs-doom-key-edge '(romacs-key-edge reset)))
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
            (romacs-doom-key-edge '(romacs-key-edge "KeyW" t nil nil))
            (should (memq #'romacs-doom--track-focus
                          (default-value 'window-buffer-change-functions)))
            (set-window-buffer (selected-window) other)
            (romacs-doom--track-focus)
            (should (equal (car (last (romacs-doom-tests--sent "*Doom*")))
                           "{\"type\":\"reset\"}\n"))
            ;; Edges in the other buffer no longer reach the game.
            (let ((sent (length (romacs-doom-tests--sent "*Doom*"))))
              (romacs-doom-key-edge '(romacs-key-edge "KeyW" nil nil nil))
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
      (should-not (eq (lookup-key special-event-map [romacs-key-edge])
                      #'romacs-doom-key-edge)))))

(defun romacs-doom-tests--size-of (window scale)
  "The game's size for WINDOW at SCALE, as `romacs-doom--size' gives it:
the surface is WINDOW's text area, its body less a column."
  (let ((w (- (window-body-width window t) (frame-char-width (window-frame window))))
        (h (window-body-height window t)))
    (list (round (* w scale)) (round (* h scale)) w h)))

(defun romacs-doom-tests--expect-size (window scale)
  "Check the game in *Doom* was last told WINDOW's size at SCALE, and
shows on a surface of WINDOW's text area."
  (pcase-let ((`(,dw ,dh ,w ,h) (romacs-doom-tests--size-of window scale)))
    (with-current-buffer "*Doom*"
      (should (equal (car (last (romacs-doom-tests--sent "*Doom*")))
                     (format "{\"type\":\"resize\",\"width\":%d,\"height\":%d}\n" dw dh)))
      (should (equal romacs-doom--size (list dw dh w h)))
      (should (equal (get-text-property (point-min) 'display)
                     `(surface :id 17 :width ,w :height ,h))))))

(defmacro romacs-doom-tests--with-graphic (&rest body)
  "Run BODY as on a graphic frame of `scale' device pixels a pixel.
A batch frame's pixels are cells, few of them: a window's body is taken
as ten pixels a line, or as `height' pixels when that is non-nil."
  (declare (indent 0))
  `(let ((scale 16.0) (height nil))
     (cl-letf* (((symbol-function 'romacs-doom--graphic-p) #'always)
                ((symbol-function 'romacs-device-scale) (lambda (&rest _) scale))
                (body-height (symbol-function 'window-body-height))
                ((symbol-function 'window-body-height)
                 (lambda (&rest args) (or height (* 10 (apply body-height args))))))
       ,@body)))

(defun romacs-doom-tests--settle ()
  "Wait for a scheduled fit to happen."
  (should (romacs-doom-tests--wait (lambda () (null romacs-doom--fit-timer)))))

(ert-deftest romacs-doom-resize ()
  "On a graphic frame the game is told its window's size in device
pixels, and the surface takes the window's; again, once sizes settle,
when that changes."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (romacs-doom-tests--with-graphic
    (romacs-doom-tests--with-game
      (let ((window (get-buffer-window "*Doom*"))
            (sent (lambda () (length (romacs-doom-tests--sent "*Doom*")))))
        (should (eq (window-buffer window) (get-buffer "*Doom*")))
        (romacs-doom-tests--expect-size window scale)
        ;; Unchanged, nothing is scheduled or sent.
        (let ((before (funcall sent)))
          (romacs-doom--schedule-fit)
          (should-not romacs-doom--fit-timer)
          (romacs-doom--fit-all)
          (should (= (funcall sent) before))
          ;; The window shrinks: the game follows once, after the debounce.
          (setq height 70)
          (romacs-doom--schedule-fit)
          (romacs-doom--schedule-fit)
          (romacs-doom-tests--settle)
          (should (= (funcall sent) (1+ before)))
          (romacs-doom-tests--expect-size window scale))))))

(ert-deftest romacs-doom-refits-on-multi-window-and-scale ()
  "When several windows show the same Doom buffer, the shared surface
fits the smallest window among them so `C-x o' to the wider pane never
truncates the narrower one to `$'.  Closing the smaller window expands
back to the remaining pane, and a monitor scale change refits."
  (let ((buffer (generate-new-buffer "*Doom selection test*"))
        (sent nil))
    (unwind-protect
        (save-window-excursion
          (delete-other-windows)
          (with-current-buffer buffer
            (romacs-doom-mode)
            (setq romacs-doom--surface 17))
          (switch-to-buffer buffer)
          (let ((big (selected-window))
                (small (split-window nil -8)))
            (set-window-buffer small buffer)
            (romacs-doom-tests--with-graphic
              (cl-letf (((symbol-function 'romacs-doom--live-p) (lambda (b) (eq b buffer)))
                        ((symbol-function 'romacs-doom--send)
                         (lambda (_buffer message) (push message sent))))
                (should (memq #'romacs-doom--schedule-fit
                              (default-value 'window-selection-change-functions)))
                ;; Both windows showing the buffer: fits the smaller one even
                ;; when `big' is selected, and `C-x o' sends no churn.
                (pcase-let ((`(,sdw ,sdh ,sw ,sh) (romacs-doom-tests--size-of small scale)))
                  (dolist (window (list big small big))
                    (select-window window)
                    (romacs-doom--schedule-fit)
                    (romacs-doom-tests--settle)
                    (should (equal (car sent) `((type . "resize") (width . ,sdw) (height . ,sdh))))
                    (should (equal (buffer-local-value 'romacs-doom--size buffer)
                                   (list sdw sdh sw sh)))))
                (should (= (length sent) 1))
                ;; Closing the smaller window expands to `big'.
                (delete-window small)
                (romacs-doom--schedule-fit)
                (romacs-doom-tests--settle)
                (pcase-let ((`(,bdw ,bdh ,bw ,bh) (romacs-doom-tests--size-of big scale)))
                  (should (equal (car sent) `((type . "resize") (width . ,bdw) (height . ,bdh))))
                  (should (equal (buffer-local-value 'romacs-doom--size buffer)
                                 (list bdw bdh bw bh))))
                (should (= (length sent) 2))
                ;; Focused again, on a monitor of half the scale.
                (should (advice-function-member-p #'romacs-doom--focus-changed
                                                  after-focus-change-function))
                (setq scale 8.0)
                (cl-letf (((symbol-function 'frame-focus-state) #'always))
                  (romacs-doom--focus-changed))
                (romacs-doom-tests--settle)
                (pcase-let ((`(,dw ,dh ,_ ,_) (romacs-doom-tests--size-of big scale)))
                  (should (equal (car sent) `((type . "resize") (width . ,dw) (height . ,dh)))))
                (should (= (length sent) 3))))))
      (kill-buffer buffer))))

(defvar romacs-pane-header)

(ert-deftest romacs-doom-fullscreen-toggles-chrome ()
  "Fullscreen shows the game alone without chrome; toggled again, or
with the buffer killed, everything is as it was.  The frame is a
graphic one, its `fullscreen' parameter recorded, not set."
  (let* ((buffer (generate-new-buffer "*Doom fullscreen test*"))
         (frame (selected-frame))
         (parameters (list (cons frame 'maximized)))
         (real-frame-parameter (symbol-function 'frame-parameter)))
    (cl-letf (((symbol-function 'romacs-doom--graphic-p) #'always)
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
            (with-current-buffer buffer (romacs-doom-mode))
            (switch-to-buffer buffer)
            (split-window)
            (let ((header header-line-format))
              (should (= (length (window-list)) 2))
              (romacs-doom-toggle-fullscreen)
              (should romacs-doom--fullscreen)
              (should (= (length (window-list)) 1))
              (should-not header-line-format)
              (should-not mode-line-format)
              (should (local-variable-p 'romacs-pane-header))
              (should-not romacs-pane-header)
              (should (eq (alist-get frame parameters) 'fullboth))
              (romacs-doom-toggle-fullscreen)
              (should-not romacs-doom--fullscreen)
              (should (= (length (window-list)) 2))
              (should (equal header-line-format header))
              (should-not (local-variable-p 'mode-line-format))
              (should-not (local-variable-p 'romacs-pane-header))
              (should (eq (alist-get frame parameters) 'maximized))
              ;; Killed while fullscreen: the frame and windows come back.
              (romacs-doom-toggle-fullscreen)
              (should (= (length (window-list)) 1))
              (kill-buffer buffer)
              (should (eq (alist-get frame parameters) 'maximized))
              (should (= (length (window-list)) 2))))
        (when (buffer-live-p buffer)
          (kill-buffer buffer))))))

(ert-deftest romacs-doom-starts-fullscreen ()
  "`romacs-doom-fullscreen' starts the game fullscreen; quitting ends it."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (save-window-excursion
    (split-window)
    (let ((romacs-doom-start-fullscreen t))
      (romacs-doom-tests--with-game
        (with-current-buffer "*Doom*"
          (should romacs-doom--fullscreen)
          (should (= (length (window-list)) 1))
          (should-not header-line-format))
        (with-current-buffer "*Doom*"
          (romacs-doom-quit))
        (should (= (length (window-list)) 2))))))

(defvar romacs-doom-tests--delegated nil
  "Events `romacs-doom-tests--other-handler' received.")

(defun romacs-doom-tests--other-handler (event)
  "A key-edge handler of another package: record EVENT."
  (interactive "e")
  (push event romacs-doom-tests--delegated))

(ert-deftest romacs-doom-keeps-another-key-edge-handler ()
  "DOOM-01: Doom passes on edges it does not take, and rebinds the
handler it replaced when its last buffer goes."
  (let ((saved (lookup-key special-event-map [romacs-key-edge]))
        (romacs-doom-tests--delegated nil))
    (unwind-protect
        (progn
          (define-key special-event-map [romacs-key-edge] #'romacs-doom-tests--other-handler)
          (let ((one (generate-new-buffer "doom one"))
                (two (generate-new-buffer "doom two")))
            (with-current-buffer one (romacs-doom-mode))
            (with-current-buffer two (romacs-doom-mode))
            (should (eq (lookup-key special-event-map [romacs-key-edge]) #'romacs-doom-key-edge))
            ;; No game is shown: the edge goes to the other handler.
            (with-temp-buffer
              (set-window-buffer (selected-window) (current-buffer))
              (romacs-doom-key-edge '(romacs-key-edge "KeyX" t nil nil)))
            (should (equal romacs-doom-tests--delegated '((romacs-key-edge "KeyX" t nil nil))))
            (kill-buffer one)
            (should (eq (lookup-key special-event-map [romacs-key-edge]) #'romacs-doom-key-edge))
            (kill-buffer two)
            (should (eq (lookup-key special-event-map [romacs-key-edge])
                        #'romacs-doom-tests--other-handler))))
      (define-key special-event-map [romacs-key-edge] saved))))

(provide 'romacs-doom-tests)
;;; romacs-doom-tests.el ends here
