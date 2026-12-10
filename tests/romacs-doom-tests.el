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
  (with-temp-buffer
    (romacs-doom-mode)
    (should (eq (key-binding (kbd "w")) #'ignore))
    (should (eq (key-binding (kbd "SPC")) #'ignore))
    (should (eq (key-binding [up]) #'ignore))
    (should (eq (key-binding (kbd "RET")) #'ignore))
    (should (eq (key-binding (kbd "C-c C-q")) #'romacs-doom-quit))
    (should (keymapp (key-binding (kbd "C-x"))))
    (should (eq (key-binding (kbd "M-x")) #'execute-extended-command))
    (should romacs-key-edge-events)
    (should (eq (lookup-key special-event-map [romacs-key-edge]) #'romacs-doom-key-edge))))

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
