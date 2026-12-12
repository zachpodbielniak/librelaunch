;;; librelaunch-test.el --- Tests for librelaunch.el -*- lexical-binding: t; -*-

;; Copyright (C) 2026 Zach Podbielniak
;; SPDX-License-Identifier: AGPL-3.0-or-later

;;; Commentary:

;; Runs the real librelaunch binary ($LAUNCH_TEST_BIN) against a private
;; library: `make emacs-check' sets the binary and private XDG directories
;; and runs this file with `emacs -Q --batch'.  No running instance, no
;; real library.

;;; Code:

(require 'ert)
(require 'seq)
(require 'librelaunch)

(defvar librelaunch-test--ready nil
  "Whether the private library has its fixture items.")

(defun librelaunch-test--setup ()
  "Point librelaunch.el at the test binary and fill the library once."
  (setq librelaunch-program (or (getenv "LAUNCH_TEST_BIN") "librelaunch"))
  (setq librelaunch-extra-arguments '("--no-c-config"))
  (unless librelaunch-test--ready
    (librelaunch--call "add" "/bin/true" "--title" "Quiet Hills" "--kind" "game")
    (librelaunch--call "add" "/bin/sh" "--title" "Tide Runner" "--kind" "game")
    (librelaunch--call "add" "/bin/echo" "--title" "Echo Tool" "--kind" "tool")
    (librelaunch--call "tag" "Quiet Hills" "cozy")
    (setq librelaunch-test--ready t)))

(ert-deftest librelaunch-test-items ()
  "The library parses into alists with titles, kinds and tags."
  (librelaunch-test--setup)
  (let* ((items (librelaunch--items))
         (hills (seq-find (lambda (i) (equal (alist-get 'title i) "Quiet Hills")) items)))
    (should (= (length items) 3))
    (should hills)
    (should (equal (alist-get 'kind hills) "game"))
    (should (equal (alist-get 'tags hills) '("cozy")))
    (should (equal (librelaunch--tags hills) "#cozy"))))

(ert-deftest librelaunch-test-candidates ()
  "Completion strings tell duplicate titles apart; annotations describe items."
  (let* ((items (list '((id . "aaaaaaaa-1") (title . "Doom") (provider . "steam") (kind . "game")
                        (playtime . 7200))
                      '((id . "bbbbbbbb-2") (title . "Doom") (provider . "lutris") (kind . "game"))
                      '((id . "cccccccc-3") (title . "Quake") (provider . "path") (kind . "game"))))
         (table (librelaunch--candidate-table items)))
    (should (gethash "Doom [steam]" table))
    (should (gethash "Doom [lutris]" table))
    (should (gethash "Quake" table))
    (let ((librelaunch--candidates table))
      (should (string-match-p "steam" (librelaunch--annotate "Doom [steam]")))
      (should (string-match-p "2h 00m" (librelaunch--annotate "Doom [steam]"))))))

(ert-deftest librelaunch-test-duration ()
  "Playtime reads like the GTK client's."
  (should (equal (librelaunch--duration 0) ""))
  (should (equal (librelaunch--duration 59) "1m"))
  (should (equal (librelaunch--duration 2700) "45m"))
  (should (equal (librelaunch--duration 45000) "12h 30m")))

(ert-deftest librelaunch-test-query ()
  "An LQL query returns the matching items, with or without the items prefix."
  (librelaunch-test--setup)
  (let ((tools (librelaunch--query-items "filter kind == \"tool\"")))
    (should (= (length tools) 1))
    (should (equal (alist-get 'title (car tools)) "Echo Tool")))
  (should (= (length (librelaunch--query-items "items | filter \"cozy\" in tags")) 1)))

(ert-deftest librelaunch-test-providers ()
  "The provider ids come from `librelaunch providers'."
  (librelaunch-test--setup)
  (let ((ids (librelaunch--provider-ids)))
    (should (member "steam" ids))
    (should (member "heroic" ids))
    (should (member "bottles" ids))))

(ert-deftest librelaunch-test-errors ()
  "A failing command signals `librelaunch-error' with its message."
  (librelaunch-test--setup)
  (let ((err (should-error (librelaunch--call "show" "No Such Item") :type 'librelaunch-error)))
    (should (string-match-p "No Such Item" (cadr err)))))

(ert-deftest librelaunch-test-list-buffer ()
  "The table lists the library; f toggles a favourite through the CLI."
  (librelaunch-test--setup)
  (save-window-excursion
    (librelaunch-list)
    (with-current-buffer "*librelaunch*"
      (should (derived-mode-p 'librelaunch-list-mode))
      (should (= (length tabulated-list-entries) 3))
      (goto-char (point-min))
      (while (and (not (eobp))
                  (not (equal (alist-get 'title (ignore-errors (librelaunch--list-item))) "Tide Runner")))
        (forward-line 1))
      (should (equal (alist-get 'title (librelaunch--list-item)) "Tide Runner"))
      (librelaunch-list-toggle-favorite)
      (should (alist-get 'favorite (librelaunch--json "show" "Tide Runner")))
      (kill-buffer))))

(ert-deftest librelaunch-test-launch ()
  "A launch runs asynchronously and records a session."
  (librelaunch-test--setup)
  (let* ((item (librelaunch--json "show" "Quiet Hills"))
         (process (librelaunch--launch-item item)))
    (with-timeout (10 (ert-fail "the launch did not finish"))
      (while (process-live-p process)
        (accept-process-output process 0.1)))
    (should (= (process-exit-status process) 0))
    (should (seq-find (lambda (row) (equal (alist-get 'title row) "Quiet Hills"))
                      (librelaunch--json "query" "sessions")))))

(ert-deftest librelaunch-test-org-link ()
  "The org link type is registered with its follow function."
  (require 'org)
  (should (assoc "librelaunch" org-link-parameters))
  (should (eq (org-link-get-parameter "librelaunch" :follow) #'librelaunch--org-follow)))

(ert-deftest librelaunch-test-media-candidates ()
  "Media entries complete by label (seasons left out) and annotate their state."
  (let* ((entries (list '((ref . "e1") (kind . "episode") (label . "Lantern Run · S01E01 · Departure")
                          (played . t) (duration . 2600000))
                        '((ref . "e2") (kind . "episode") (label . "Lantern Run · S01E02 · The Long Haul")
                          (position . 30000) (duration . 2600000))
                        '((ref . "s1") (kind . "season") (label . "Season 1"))
                        '((ref . "x") (kind . "episode") (label . "Lantern Run · S01E02 · The Long Haul"))))
         (table (librelaunch--media-candidates entries)))
    (should (gethash "Lantern Run · S01E01 · Departure" table))
    (should-not (gethash "Season 1" table))
    (should (gethash "Lantern Run · S01E02 · The Long Haul [x]" table))
    (should (equal (librelaunch--media-state (nth 0 entries)) "watched"))
    (should (equal (librelaunch--media-state (nth 1 entries)) "0:30/43:20"))
    (should (equal (librelaunch--clock 3723000) "1:02:03"))))

(ert-deftest librelaunch-test-media-empty ()
  "Without media servers the media commands answer with nothing."
  (librelaunch-test--setup)
  (should-not (librelaunch--json "media" "servers"))
  (should-not (librelaunch--json "media" "continue"))
  (should-not (librelaunch--json "media" "libraries"))
  (should-error (librelaunch-media-continue) :type 'user-error)
  (should-error (librelaunch-media-libraries) :type 'user-error))

(ert-deftest librelaunch-test-library-candidates ()
  "Libraries complete as \"SERVER / NAME\" and say when they are out of All items."
  (let* ((libraries (list '((server_name . "nas-main") (server . "5313b46b") (id . "v1") (name . "Movies")
                            (kind . "movies") (items . 2105) (in_all_items . t))
                          '((server_name . "nas-main") (server . "5313b46b") (id . "v3") (name . "Music")
                            (kind . "music") (items . 4041) (in_all_items . nil))))
         (table (librelaunch--library-candidates libraries)))
    (should (equal (librelaunch--get (gethash "nas-main / Music" table) 'id) "v3"))
    (should (equal (librelaunch--library-annotation (nth 0 libraries)) "  movies, 2105 items"))
    (should (equal (librelaunch--library-annotation (nth 1 libraries))
                   "  music, 4041 items, not in All items"))))

(provide 'librelaunch-test)

;;; librelaunch-test.el ends here
