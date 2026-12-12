;;; librelaunch.el --- Launch apps and games from your librelaunch library -*- lexical-binding: t; -*-

;; Copyright (C) 2026 Zach Podbielniak

;; Author: Zach Podbielniak
;; Version: 0.15.0
;; Package-Requires: ((emacs "28.1"))
;; Keywords: games, tools, processes
;; SPDX-License-Identifier: AGPL-3.0-or-later

;; This program is free software: you can redistribute it and/or modify
;; it under the terms of the GNU Affero General Public License as
;; published by the Free Software Foundation, either version 3 of the
;; License, or (at your option) any later version.

;; This program is distributed in the hope that it will be useful,
;; but WITHOUT ANY WARRANTY; without even the implied warranty of
;; MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
;; GNU Affero General Public License for more details.

;; You should have received a copy of the GNU Affero General Public License
;; along with this program.  If not, see <https://www.gnu.org/licenses/>.

;;; Commentary:

;; An Emacs front end for librelaunch, the app and game launcher.  It
;; drives the `librelaunch' command line (always with --format=json), so
;; it works whether or not a librelaunch instance (the GTK window or
;; `librelaunch --daemon') is running; with one, launches are handed to
;; it and tracked there.
;;
;; Commands:
;;
;;   `librelaunch-launch'    pick an item with completion and launch it
;;   `librelaunch-list'      the library in a table (RET launches, ? helps)
;;   `librelaunch-query'     the items an LQL query returns, in a table
;;   `librelaunch-show'      an item's details, profiles, notes and history
;;   `librelaunch-sessions'  the launch history
;;   `librelaunch-stop'      stop a running item
;;   `librelaunch-scan'      scan the providers for new items
;;   `librelaunch-media-continue'  resume a movie or the next episode, any server
;;   `librelaunch-media-episodes'  play one episode of a show (or track of an album)
;;   `librelaunch-media-sync'      sync the media servers (Jellyfin, Plex)
;;
;; Completion candidates carry the category `librelaunch-item' and an
;; annotation (kind, provider, playtime, tags), so marginalia, vertico,
;; consult and embark work with them.  In org, [[librelaunch:ID][Title]]
;; links launch the item; `org-store-link' in the library table stores one.

;;; Code:

(require 'cl-lib)
(require 'subr-x)
(require 'tabulated-list)

(defgroup librelaunch nil
  "Launch apps and games from your librelaunch library."
  :group 'applications
  :prefix "librelaunch-")

(defcustom librelaunch-program "librelaunch"
  "The librelaunch executable."
  :type 'string
  :group 'librelaunch)

(defcustom librelaunch-extra-arguments '()
  "Arguments put before every verb, such as (\"--config\" \"~/x.yaml\")."
  :type '(repeat string)
  :group 'librelaunch)

(defcustom librelaunch-show-hidden nil
  "Whether the library table and completion include hidden items."
  :type 'boolean
  :group 'librelaunch)

(defcustom librelaunch-list-sort "title"
  "How `librelaunch-list' orders the library.
One of title, last-played, added, playtime or rating."
  :type '(choice (const "title") (const "last-played") (const "added")
                 (const "playtime") (const "rating"))
  :group 'librelaunch)

(defcustom librelaunch-launch-hook nil
  "Functions called with the item (an alist) after a launch starts."
  :type 'hook
  :group 'librelaunch)

;;;; Running the command line

(define-error 'librelaunch-error "librelaunch")

(defun librelaunch--call (&rest args)
  "Run librelaunch with ARGS; return its standard output.
Signal `librelaunch-error' with its message when it fails."
  (with-temp-buffer
    (let* ((stderr (make-temp-file "librelaunch-stderr"))
           (status (apply #'process-file librelaunch-program nil
                          (list (current-buffer) stderr) nil
                          (append librelaunch-extra-arguments args))))
      (unwind-protect
          (if (and (integerp status) (zerop status))
              (buffer-string)
            (signal 'librelaunch-error
                    (list (string-trim
                           (with-temp-buffer
                             (insert-file-contents stderr)
                             (if (string-empty-p (buffer-string))
                                 (format "%s exited with %s" librelaunch-program status)
                               (buffer-string)))))))
        (delete-file stderr)))))

(defun librelaunch--json (&rest args)
  "Run librelaunch with ARGS and --format=json; return the parsed JSON.
Objects become alists, arrays lists."
  (let ((text (apply #'librelaunch--call (append args '("--format=json")))))
    (if (string-empty-p (string-trim text))
        nil
      (json-parse-string text :object-type 'alist :array-type 'list
                         :null-object nil :false-object nil))))

(defun librelaunch--items ()
  "Every item of the library, as alists."
  (apply #'librelaunch--json "list" "--sort" librelaunch-list-sort
         (if librelaunch-show-hidden '("--hidden") '())))

(defun librelaunch--get (item key)
  "KEY of ITEM (an alist)."
  (alist-get key item))

;;;; Formatting

(defun librelaunch--duration (seconds)
  "SECONDS as \"12h 30m\", \"45m\" or \"\"."
  (let ((seconds (or seconds 0)))
    (cond ((<= seconds 0) "")
          ((>= seconds 3600) (format "%dh %02dm" (/ seconds 3600) (/ (% seconds 3600) 60)))
          (t (format "%dm" (max 1 (/ seconds 60)))))))

(defun librelaunch--tags (item)
  "ITEM's tags as \"#a #b\"."
  (mapconcat (lambda (tag) (concat "#" tag)) (librelaunch--get item 'tags) " "))

;;;; Completion

(defvar librelaunch--candidates nil
  "Candidate string -> item alist, for the completion in progress.")

(defun librelaunch--candidate-table (items)
  "A hash table of completion strings for ITEMS.
Two items with the same title are told apart by their provider."
  (let ((table (make-hash-table :test #'equal))
        (counts (make-hash-table :test #'equal)))
    (dolist (item items)
      (cl-incf (gethash (librelaunch--get item 'title) counts 0)))
    (dolist (item items)
      (let* ((title (librelaunch--get item 'title))
             (name (if (> (gethash title counts) 1)
                       (format "%s [%s]" title (librelaunch--get item 'provider))
                     title)))
        (when (gethash name table)
          (setq name (format "%s [%s]" name (substring (librelaunch--get item 'id) 0 8))))
        (puthash name item table)))
    table))

(defun librelaunch--annotate (candidate)
  "The annotation of CANDIDATE: kind, provider, playtime, tags."
  (when-let* ((item (and librelaunch--candidates (gethash candidate librelaunch--candidates))))
    (concat (propertize " " 'display '(space :align-to 40))
            (propertize (format "%-6s %-9s %8s  %s"
                                (librelaunch--get item 'kind)
                                (librelaunch--get item 'provider)
                                (librelaunch--duration (librelaunch--get item 'playtime))
                                (librelaunch--tags item))
                        'face 'completions-annotations))))

(defun librelaunch-read-item (&optional prompt items)
  "Read an item with completion and return its alist.
PROMPT defaults to \"Item: \"; ITEMS defaults to the whole library."
  (let* ((items (or items (librelaunch--items)))
         (librelaunch--candidates (librelaunch--candidate-table items))
         (table librelaunch--candidates)
         (choice (completing-read
                  (or prompt "Item: ")
                  (lambda (string predicate action)
                    (if (eq action 'metadata)
                        '(metadata (category . librelaunch-item)
                                   (annotation-function . librelaunch--annotate)
                                   (display-sort-function . identity))
                      (complete-with-action action table string predicate)))
                  nil t)))
    (or (gethash choice table)
        (user-error "No item \"%s\"" choice))))

;;;; Launching

(defun librelaunch--launch-item (item &optional profile)
  "Launch ITEM (an alist), with PROFILE when given.
It runs asynchronously: the process stays while the program runs, so
the session and playtime are recorded (or a running instance tracks it)."
  (let* ((id (librelaunch--get item 'id))
         (title (librelaunch--get item 'title))
         (buffer (generate-new-buffer-name (format " *librelaunch %s*" title)))
         (process (apply #'start-file-process (format "librelaunch %s" title) buffer
                         librelaunch-program
                         (append librelaunch-extra-arguments
                                 (list "launch" id "--quiet")
                                 (when profile (list "--profile" profile))))))
    (set-process-query-on-exit-flag process nil)
    (set-process-sentinel
     process
     (lambda (proc _event)
       (when (memq (process-status proc) '(exit signal))
         (let ((output (with-current-buffer (process-buffer proc)
                         (string-trim (buffer-string)))))
           (if (zerop (process-exit-status proc))
               (message "librelaunch: %s finished" title)
             (message "librelaunch: %s: %s" title
                      (if (string-empty-p output) (process-exit-status proc) output))))
         (kill-buffer (process-buffer proc)))))
    (message "librelaunch: launching %s" title)
    (run-hook-with-args 'librelaunch-launch-hook item)
    process))

;;;###autoload
(defun librelaunch-launch (item &optional profile)
  "Launch ITEM, chosen with completion.
With a prefix argument, choose one of its profiles (PROFILE) first."
  (interactive
   (let ((item (librelaunch-read-item "Launch: ")))
     (list item
           (when current-prefix-arg
             (completing-read "Profile: "
                              (mapcar (lambda (p) (librelaunch--get p 'name))
                                      (librelaunch--get
                                       (librelaunch--json "show" (librelaunch--get item 'id))
                                       'profiles))
                              nil t)))))
  (librelaunch--launch-item item profile))

;;;###autoload
(defun librelaunch-stop (item)
  "Stop ITEM's running session (needs a running librelaunch instance)."
  (interactive (list (librelaunch-read-item "Stop: ")))
  (librelaunch--call "stop" (librelaunch--get item 'id))
  (message "librelaunch: stopped %s" (librelaunch--get item 'title)))

(defun librelaunch--provider-ids ()
  "The ids of the providers (the first column of `librelaunch providers')."
  (delq nil (mapcar (lambda (line) (car (split-string line nil t)))
                    (split-string (librelaunch--call "providers") "\n" t))))

;;;###autoload
(defun librelaunch-scan (&optional provider)
  "Scan the providers (or only PROVIDER) for new items."
  (interactive
   (list (when current-prefix-arg
           (completing-read "Provider: " (librelaunch--provider-ids) nil t))))
  (message "librelaunch: scanning…")
  (message "librelaunch: %s"
           (string-trim (apply #'librelaunch--call "scan" (when provider (list provider))))))

;;;; Showing an item

(defvar-local librelaunch--item nil
  "The item a `librelaunch-show' buffer shows.")

(defvar librelaunch-query-history nil
  "History of `librelaunch-query'.")

;;;###autoload
(defun librelaunch-show (item)
  "Show ITEM's details, profiles, notes, links and history."
  (interactive (list (librelaunch-read-item "Show: ")))
  (let ((text (librelaunch--call "show" (librelaunch--get item 'id)))
        (buffer (get-buffer-create (format "*librelaunch: %s*" (librelaunch--get item 'title)))))
    (with-current-buffer buffer
      (let ((inhibit-read-only t))
        (erase-buffer)
        (insert text)
        (goto-char (point-min)))
      (special-mode)
      (setq-local librelaunch--item item)
      (local-set-key (kbd "RET") #'librelaunch-show-launch)
      (local-set-key (kbd "g") (lambda () (interactive) (librelaunch-show item))))
    (pop-to-buffer buffer)))

(defun librelaunch-show-launch ()
  "Launch the item this buffer shows."
  (interactive)
  (librelaunch--launch-item librelaunch--item))

;;;; The library table

(defvar-local librelaunch--list-items nil
  "The items the table shows, by id.")

(defvar-local librelaunch--list-query nil
  "The LQL query the table shows, or nil for the library.")

(defvar librelaunch-list-mode-map
  (let ((map (make-sparse-keymap)))
    (set-keymap-parent map tabulated-list-mode-map)
    (define-key map (kbd "RET") #'librelaunch-list-launch)
    (define-key map (kbd "o") #'librelaunch-list-show)
    (define-key map (kbd "f") #'librelaunch-list-toggle-favorite)
    (define-key map (kbd "t") #'librelaunch-list-tag)
    (define-key map (kbd "T") #'librelaunch-list-untag)
    (define-key map (kbd "n") #'librelaunch-list-note)
    (define-key map (kbd "k") #'librelaunch-list-stop)
    (define-key map (kbd "/") #'librelaunch-query)
    (define-key map (kbd "s") #'librelaunch-scan)
    (define-key map (kbd "w") #'librelaunch-list-copy-id)
    map)
  "Keys of `librelaunch-list-mode'.")

(define-derived-mode librelaunch-list-mode tabulated-list-mode "librelaunch"
  "The librelaunch library as a table.

\\{librelaunch-list-mode-map}"
  (setq tabulated-list-format
        [("Title" 34 t)
         ("Kind" 6 t)
         ("Provider" 10 t)
         ("Played" 9 librelaunch--sort-playtime :right-align t)
         ("★" 2 t)
         ("Tags" 0 nil)])
  (setq tabulated-list-padding 1)
  (add-hook 'tabulated-list-revert-hook #'librelaunch--list-refresh nil t)
  (tabulated-list-init-header))

(defun librelaunch--sort-playtime (a b)
  "Whether row A played less than row B."
  (< (or (librelaunch--get (gethash (car a) librelaunch--list-items) 'playtime) 0)
     (or (librelaunch--get (gethash (car b) librelaunch--list-items) 'playtime) 0)))

(defun librelaunch--list-entries (items)
  "Table rows for ITEMS, remembering them by id."
  (setq librelaunch--list-items (make-hash-table :test #'equal))
  (mapcar (lambda (item)
            (let ((id (librelaunch--get item 'id)))
              (puthash id item librelaunch--list-items)
              (list id
                    (vector (librelaunch--get item 'title)
                            (or (librelaunch--get item 'kind) "")
                            (or (librelaunch--get item 'provider) "")
                            (librelaunch--duration (librelaunch--get item 'playtime))
                            (if (librelaunch--get item 'favorite) "★" "")
                            (librelaunch--tags item)))))
          items))

(defun librelaunch--query-items (query)
  "The items QUERY (an LQL pipeline after \"items |\") returns, as alists."
  (let* ((rows (librelaunch--json "query" (if (string-prefix-p "items" query)
                                              query
                                            (concat "items | " query))))
         (library (librelaunch--items))
         (by-id (make-hash-table :test #'equal)))
    (dolist (item library)
      (puthash (librelaunch--get item 'id) item by-id))
    (delq nil (mapcar (lambda (row) (gethash (librelaunch--get row 'id) by-id)) rows))))

(defun librelaunch--list-refresh ()
  "Read the library (or the query) again."
  (setq tabulated-list-entries
        (librelaunch--list-entries
         (if librelaunch--list-query
             (librelaunch--query-items librelaunch--list-query)
           (librelaunch--items)))))

(defun librelaunch--list-show (query)
  "Show the table for QUERY (nil for the whole library)."
  (let ((buffer (get-buffer-create (if query "*librelaunch query*" "*librelaunch*"))))
    (with-current-buffer buffer
      (librelaunch-list-mode)
      (setq librelaunch--list-query query)
      (setq header-line-format
            (when query (format " LQL: items | %s" (string-remove-prefix "items | " query))))
      (librelaunch--list-refresh)
      (tabulated-list-print))
    (pop-to-buffer-same-window buffer)))

;;;###autoload
(defun librelaunch-list ()
  "Show the library as a table."
  (interactive)
  (librelaunch--list-show nil))

;;;###autoload
(defun librelaunch-query (query)
  "Show the items the LQL QUERY returns.
QUERY continues \"items |\": \"filter playtime_h > 10 | sort rating DESC\"."
  (interactive (list (read-string "LQL: items | " nil 'librelaunch-query-history)))
  (librelaunch--list-show query))

(defun librelaunch--list-item ()
  "The item on this row."
  (or (and librelaunch--list-items (gethash (tabulated-list-get-id) librelaunch--list-items))
      (user-error "No item on this line")))

(defun librelaunch-list-launch ()
  "Launch the item on this row."
  (interactive)
  (librelaunch--launch-item (librelaunch--list-item)))

(defun librelaunch-list-show ()
  "Show the item on this row."
  (interactive)
  (librelaunch-show (librelaunch--list-item)))

(defun librelaunch-list-stop ()
  "Stop the item on this row."
  (interactive)
  (librelaunch-stop (librelaunch--list-item)))

(defun librelaunch--list-revert ()
  "Refresh the table, keeping the line."
  (let ((line (line-number-at-pos)))
    (revert-buffer)
    (goto-char (point-min))
    (forward-line (1- line))))

(defun librelaunch-list-toggle-favorite ()
  "Mark or unmark the item on this row as a favourite."
  (interactive)
  (let ((item (librelaunch--list-item)))
    (librelaunch--call "edit" (librelaunch--get item 'id)
                       (if (librelaunch--get item 'favorite) "--no-favorite" "--favorite"))
    (librelaunch--list-revert)))

(defun librelaunch-list-tag (tag)
  "Add TAG to the item on this row."
  (interactive (list (read-string "Tag: ")))
  (librelaunch--call "tag" (librelaunch--get (librelaunch--list-item) 'id) tag)
  (librelaunch--list-revert))

(defun librelaunch-list-untag (tag)
  "Remove TAG from the item on this row."
  (interactive
   (list (completing-read "Remove tag: " (librelaunch--get (librelaunch--list-item) 'tags) nil t)))
  (librelaunch--call "untag" (librelaunch--get (librelaunch--list-item) 'id) tag)
  (librelaunch--list-revert))

(defun librelaunch-list-note (text)
  "Add a note with TEXT to the item on this row."
  (interactive (list (read-string "Note: ")))
  (librelaunch--call "note" (librelaunch--get (librelaunch--list-item) 'id) text)
  (message "librelaunch: note added"))

(defun librelaunch-list-copy-id ()
  "Copy the id of the item on this row."
  (interactive)
  (let ((id (librelaunch--get (librelaunch--list-item) 'id)))
    (kill-new id)
    (message "%s" id)))

;;;; History

;;;###autoload
(defun librelaunch-sessions ()
  "Show the launch history."
  (interactive)
  (let ((rows (librelaunch--json "query" "sessions"))
        (buffer (get-buffer-create "*librelaunch sessions*")))
    (with-current-buffer buffer
      (tabulated-list-mode)
      (setq tabulated-list-format
            [("Started" 20 t) ("Title" 34 t) ("Length" 9 nil :right-align t) ("Exit" 5 nil :right-align t)])
      (setq tabulated-list-entries
            (mapcar (lambda (row)
                      (list (librelaunch--get row 'id)
                            (vector (or (librelaunch--get row 'started) "")
                                    (or (librelaunch--get row 'title) "")
                                    (if (librelaunch--get row 'ended)
                                        (librelaunch--duration (librelaunch--get row 'duration))
                                      "running")
                                    (let ((status (librelaunch--get row 'exit_status)))
                                      (if status (number-to-string status) "")))))
                    rows))
      (tabulated-list-init-header)
      (tabulated-list-print))
    (pop-to-buffer buffer)))

;;;; Media servers

(defun librelaunch--clock (ms)
  "MS milliseconds as \"1:02:03\" or \"2:03\"."
  (let ((seconds (/ (or ms 0) 1000)))
    (if (>= seconds 3600)
        (format "%d:%02d:%02d" (/ seconds 3600) (% (/ seconds 60) 60) (% seconds 60))
      (format "%d:%02d" (/ seconds 60) (% seconds 60)))))

(defun librelaunch--media-state (entry)
  "\"watched\", \"0:30/43:20\" or the length of ENTRY (an alist)."
  (cond ((librelaunch--get entry 'played) "watched")
        ((> (or (librelaunch--get entry 'position) 0) 0)
         (format "%s/%s" (librelaunch--clock (librelaunch--get entry 'position))
                 (librelaunch--clock (librelaunch--get entry 'duration))))
        (t (librelaunch--clock (librelaunch--get entry 'duration)))))

(defun librelaunch--media-candidates (entries)
  "A hash table of completion strings for media ENTRIES (alists).
Each string is the entry's label; a repeated label gets its ref."
  (let ((table (make-hash-table :test #'equal)))
    (dolist (entry entries)
      (unless (equal (librelaunch--get entry 'kind) "season")
        (let ((name (librelaunch--get entry 'label)))
          (when (gethash name table)
            (setq name (format "%s [%s]" name (librelaunch--get entry 'ref))))
          (puthash name entry table))))
    table))

(defun librelaunch--read-entry (prompt entries)
  "Read one of ENTRIES with completion, PROMPT first; return its alist."
  (let* ((table (librelaunch--media-candidates entries))
         (choice (completing-read
                  prompt
                  (lambda (string predicate action)
                    (if (eq action 'metadata)
                        `(metadata (category . librelaunch-media)
                                   (annotation-function
                                    . ,(lambda (c)
                                         (when-let* ((e (gethash c table)))
                                           (concat (propertize " " 'display '(space :align-to 60))
                                                   (propertize (librelaunch--media-state e)
                                                               'face 'completions-annotations)))))
                                   (display-sort-function . identity))
                      (complete-with-action action table string predicate)))
                  nil t)))
    (or (gethash choice table) (user-error "Nothing called \"%s\"" choice))))

(defun librelaunch--media-play (item-id &optional ref title)
  "Play ITEM-ID (the episode or track REF when given) asynchronously.
TITLE names it in messages."
  (let* ((title (or title item-id))
         (buffer (generate-new-buffer-name (format " *librelaunch %s*" title)))
         (process (apply #'start-file-process (format "librelaunch %s" title) buffer
                         librelaunch-program
                         (append librelaunch-extra-arguments
                                 (list "media" "play" item-id "--quiet")
                                 (when ref (list "--episode" ref))))))
    (set-process-query-on-exit-flag process nil)
    (set-process-sentinel
     process
     (lambda (proc _event)
       (when (memq (process-status proc) '(exit signal))
         (let ((output (with-current-buffer (process-buffer proc) (string-trim (buffer-string)))))
           (unless (zerop (process-exit-status proc))
             (message "librelaunch: %s: %s" title
                      (if (string-empty-p output) (process-exit-status proc) output))))
         (kill-buffer (process-buffer proc)))))
    (message "librelaunch: playing %s" title)
    process))

;;;###autoload
(defun librelaunch-media-continue ()
  "Resume a movie or play the next episode, from every media server."
  (interactive)
  (let* ((entries (librelaunch--json "media" "continue"))
         (entry (if entries
                    (librelaunch--read-entry "Continue: " entries)
                  (user-error "Nothing to continue")))
         (kind (librelaunch--get entry 'kind)))
    (librelaunch--media-play (librelaunch--get entry 'item_id)
                             (unless (equal kind "movie") (librelaunch--get entry 'ref))
                             (librelaunch--get entry 'label))))

;;;###autoload
(defun librelaunch-media-episodes (item)
  "Play one episode of the show ITEM (or one track of an album)."
  (interactive
   (list (librelaunch-read-item
          "Show or album: "
          (append (librelaunch--json "list" "--kind" "show")
                  (librelaunch--json "list" "--kind" "album")))))
  (let* ((id (librelaunch--get item 'id))
         (entry (librelaunch--read-entry (format "%s: " (librelaunch--get item 'title))
                                         (librelaunch--json "media" "episodes" id))))
    (librelaunch--media-play id (librelaunch--get entry 'ref) (librelaunch--get entry 'label))))

(defun librelaunch--library-candidates (libraries)
  "A table of LIBRARIES (alists from `media libraries') by their label.
The label is \"SERVER / NAME\"; the value is the library."
  (let ((table (make-hash-table :test #'equal)))
    (dolist (library libraries)
      (puthash (format "%s / %s" (librelaunch--get library 'server_name)
                       (librelaunch--get library 'name))
               library table))
    table))

(defun librelaunch--library-annotation (library)
  "Kind, item count and All items state of LIBRARY, for completion."
  (format "  %s, %s items%s" (librelaunch--get library 'kind)
          (or (librelaunch--get library 'items) 0)
          (if (librelaunch--get library 'in_all_items) "" ", not in All items")))

;;;###autoload
(defun librelaunch-media-libraries ()
  "Put a media server's library in All items, or keep it out.
Completes over every server's libraries (Jellyfin views, Plex sections)
and switches the one chosen."
  (interactive)
  (let* ((servers (librelaunch--json "media" "servers"))
         (libraries (mapcar (lambda (library)
                              (let ((server (seq-find (lambda (s) (equal (librelaunch--get s 'id)
                                                                         (librelaunch--get library 'server)))
                                                      servers)))
                                (cons (cons 'server_name (if server (librelaunch--get server 'name)
                                                           (librelaunch--get library 'server)))
                                      library)))
                            (librelaunch--json "media" "libraries")))
         (table (if libraries
                    (librelaunch--library-candidates libraries)
                  (user-error "No media libraries (add a server and sync it first)")))
         (completion-extra-properties
          (list :annotation-function
                (lambda (label) (librelaunch--library-annotation (gethash label table)))))
         (library (gethash (completing-read "Library: " table nil t) table))
         (show (not (librelaunch--get library 'in_all_items))))
    (librelaunch--call "media" "library" (if show "show" "hide")
                       (librelaunch--get library 'server) (librelaunch--get library 'id))
    (message "librelaunch: %s %s All items" (librelaunch--get library 'name)
             (if show "is back in" "left"))))

;;;###autoload
(defun librelaunch-media-sync (&optional full)
  "Sync the media servers into the library; with a prefix argument, FULL."
  (interactive "P")
  (let ((process (apply #'start-file-process "librelaunch media sync" nil librelaunch-program
                        (append librelaunch-extra-arguments (list "media" "sync")
                                (when full (list "--full"))))))
    (set-process-filter process (lambda (_proc output) (message "librelaunch: %s" (string-trim output))))
    (message "librelaunch: syncing media servers")
    process))

;;;; Org links

(defun librelaunch--org-follow (id &optional _arg)
  "Launch the item ID of a librelaunch: link."
  (librelaunch--launch-item (librelaunch--json "show" id)))

(defun librelaunch--org-store ()
  "Store a link to the item on this row of the library table."
  (when (derived-mode-p 'librelaunch-list-mode)
    (let ((item (librelaunch--list-item)))
      (org-link-store-props :type "librelaunch"
                            :link (concat "librelaunch:" (librelaunch--get item 'id))
                            :description (librelaunch--get item 'title)))))

(defun librelaunch--org-complete (&optional _arg)
  "Complete a librelaunch: link."
  (concat "librelaunch:" (librelaunch--get (librelaunch-read-item "Link to: ") 'id)))

(with-eval-after-load 'org
  (when (fboundp 'org-link-set-parameters)
    (org-link-set-parameters "librelaunch"
                             :follow #'librelaunch--org-follow
                             :store #'librelaunch--org-store
                             :complete #'librelaunch--org-complete)))

(declare-function org-link-store-props "ol" (&rest plist))
(declare-function org-link-set-parameters "ol" (type &rest parameters))

(provide 'librelaunch)

;;; librelaunch.el ends here
