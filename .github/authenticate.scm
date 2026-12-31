;;; SPDX-License-Identifier: GPL-3.0-or-later
;;;
;;; Check the signatures of the commits pinned in .guix-channel, for the channels
;;; that have an introduction.  Run it from the repository:
;;;
;;;   guix repl -- .github/authenticate.scm

(use-modules (guix build utils)
             (ice-9 match))

(define* (invoke/retry command #:key (attempts 6) (delay 15))
  "Run COMMAND, a list, up to ATTEMPTS times, waiting longer each time."
  (unless (zero? (apply system* command))
    (when (= attempts 1)
      (error "command failed" command))
    (sleep delay)
    (invoke/retry command #:attempts (- attempts 1) #:delay (* 2 delay))))

(define (field channel key)
  "Return the arguments of KEY in CHANNEL."
  (assq-ref (cdr channel) key))

(define (authenticate channel)
  (match (field channel 'introduction)
    (#f (format #t "~a has no signatures to check~%" (car (field channel 'name))))
    ((('channel-introduction . introduction))
     (match (list (assq-ref introduction 'commit) (assq-ref introduction 'signer))
       (((start) (signer))
        (let ((directory (mkdtemp "/tmp/channel-XXXXXX")))
          (invoke/retry (list "git" "clone" "--quiet" "--no-checkout"
                              (car (field channel 'url)) directory))
          (with-directory-excursion directory
            ;; The keys that may sign are on their own branch.
            (invoke "git" "branch" "keyring" "origin/keyring")
            (invoke "git" "checkout" "--quiet" "--detach"
                    (car (field channel 'commit)))
            (invoke "guix" "git" "authenticate" start signer))
          (delete-file-recursively directory)))))))

(match (call-with-input-file ".guix-channel" read)
  (('channel . fields)
   (match (assq 'dependencies fields)
     (('dependencies . channels) (for-each authenticate channels)))))
