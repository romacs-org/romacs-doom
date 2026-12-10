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

(ert-deftest romacs-doom-lifecycle ()
  "Start the real program, show it, route keys, and clean up on kill."
  (skip-unless (file-executable-p romacs-doom-tests--program))
  (let* ((connected nil) (bound nil) (destroyed nil) (detached nil)
         (data (make-temp-file "romacs-doom-data-" t))
         (romacs-doom-program romacs-doom-tests--program)
         (romacs-doom-data-directory data)
         (romacs-doom-wad null-device)
         (romacs-doom-extra-arguments '("--test-pattern"))
         (romacs-key-edge-events nil)
         process socket-dir)
    (cl-letf (((symbol-function 'romacs-surface-connect-stream)
               (lambda (path) (setq connected path) 'stream))
              ((symbol-function 'romacs-surface-bind)
               (lambda (stream producer width height)
                 (setq bound (list stream producer width height)) 17))
              ((symbol-function 'romacs-surface-destroy)
               (lambda (id) (setq destroyed id) t))
              ((symbol-function 'romacs-surface-detach-stream)
               (lambda (stream) (setq detached stream))))
      (unwind-protect
          (progn
            (romacs-doom)
            (with-current-buffer "*Doom*"
              (setq process romacs-doom--process
                    socket-dir romacs-doom--socket-dir)
              (should (process-live-p process))
              (should (romacs-doom-tests--wait (lambda () bound)))
              (should (equal connected (expand-file-name "frames.sock" socket-dir)))
              (should (equal bound '(stream 1 640 400)))
              (should (equal (get-text-property (point-min) 'display)
                             '(surface :id 17 :width 640 :height 400)))
              (should (equal romacs-doom--status "running"))
              ;; Key edges reach the game without disturbing it.
              (let ((window (selected-window)))
                (set-window-buffer window (current-buffer))
                (romacs-doom-key-edge '(romacs-key-edge "KeyW" t nil nil))
                (romacs-doom-key-edge '(romacs-key-edge "KeyW" nil nil nil))
                (romacs-doom-key-edge '(romacs-key-edge reset)))
              (accept-process-output nil 0.2)
              (should (process-live-p process)))
            (kill-buffer "*Doom*")
            (should (equal destroyed 17))
            (should (eq detached 'stream))
            (should-not (file-exists-p socket-dir))
            (should (romacs-doom-tests--wait (lambda () (not (process-live-p process)))))
            (should (eq (process-exit-status process) 0)))
        (when (get-buffer "*Doom*")
          (kill-buffer "*Doom*"))
        (when (and process (process-live-p process))
          (delete-process process))
        (delete-directory data t)))))

(provide 'romacs-doom-tests)
;;; romacs-doom-tests.el ends here
