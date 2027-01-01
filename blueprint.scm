;;; SPDX-License-Identifier: GPL-3.0-or-later
;;;
;;; The commands for working on Praxis, run with BLUE; `blue help' lists them.

(use-modules (blue computation)
             (blue states)
             (blue subprocess)
             (blue types blueprint)
             (blue types command)
             (blue types configuration)
             (blue types variable)
             (ice-9 ftw)
             (ice-9 match)
             (srfi srfi-19))

(define (setting name default)
  "Return the value of the variable NAME, or DEFAULT if it is not set."
  (computation-ask/cps name
                       (lambda (value) (or value default))
                       (const default)))

;; Through the shell, because BLUE follows links to programs, and a pulled Guix
;; finds its channels only when it runs from its profile.
(define (run . command)
  (zero? (popen "sh" (append '("-c" "exec \"$@\"" "sh") command)
                #:working-directory #%?srcdir)))

(define %pinned-guix
  "guix time-machine -C channels.scm --")

(define (substitute-options)
  (match (setting 'URL #f)
    (#f '())
    (urls (list (string-append "--substitute-urls=" urls)))))

(define (guix-command default)
  "Return the command that runs Guix, as a list: the variable GUIX, or DEFAULT."
  (match (string-tokenize (setting 'GUIX default))
    ;; The substitute servers apply to the download of the pinned Guix too.
    (("guix" "time-machine" . rest)
     (append '("guix" "time-machine") (substitute-options) rest))
    (command command)))

(define* (guix arguments #:key (default %pinned-guix))
  (apply run (append (guix-command default) arguments)))

(define (build-options)
  (append '("--keep-going" "--verbosity=1")
          (if (dry-build?) '("--dry-run" "--no-grafts") '())
          (substitute-options)))

(define (print-header action target)
  (format #t "\t~a\t~a~%" action target)
  (force-output))

(define* (run-each action command files #:key (default %pinned-guix))
  "Run COMMAND, a list, on each of FILES until one fails."
  (match files
    (() #t)
    ((file . rest)
     (print-header action file)
     (and (guix (append command (list "-L" "modules") (build-options)
                        (list file))
                #:default default)
          (run-each action command rest #:default default)))))

(define (or-default files default)
  (if (null? files) (list default) files))

(define-command (build-os-command files)
  ((invoke "build-os")
   (category 'deployment)
   (synopsis "Build Guix System")
   (help "[FILES] ...
Build the systems of FILES, or of examples/config.scm, without installing
them."))
  (run-each "BUILD OS" '("system" "build")
            (or-default files "examples/config.scm")))

(define-command (build-home-command files)
  ((invoke "build-home")
   (category 'deployment)
   (synopsis "Build Guix Home")
   (help "[FILES] ...
Build the home environments of FILES, or of tests/home.scm, without installing
them."))
  (run-each "BUILD HOME" '("home" "build")
            (or-default files "tests/home.scm")))

(define (deploy-files)
  "Return the files of the machines in deploy/."
  (map (lambda (name) (string-append "deploy/" name))
       (or (scandir (in-vicinity #%?srcdir "deploy")
                    (lambda (name) (string-suffix? ".scm" name)))
           '())))

(define-command (deploy-os-command files)
  ((invoke "deploy-os")
   (category 'deployment)
   (synopsis "Deploy Guix System to other computers")
   (help "[FILES] ...
Deploy the machines of FILES, or of every .scm file in deploy/, over SSH.  See
examples/deploy.scm."))
  (match (if (null? files) (deploy-files) files)
    (()
     (format (current-error-port)
             "deploy-os: no files in deploy/; see examples/deploy.scm~%")
     #f)
    (files
     ;; The computer's own Guix, as for reconfigure-os.
     (run-each "DEPLOY OS" '("deploy") files #:default "guix"))))

(define %images
  '("live" "netboot" "offline"))

(define (build-image variant)
  (let ((iso (format #f "dist/praxis-~a-~a.iso"
                     variant
                     (date->string (current-date) "~Y~m~d"))))
    (print-header "BUILD ISO" iso)
    (let ((dist (in-vicinity #%?srcdir "dist")))
      (unless (or (dry-build?) (file-exists? dist))
        (mkdir dist)))
    (guix (append (if (string=? variant "netboot")
                      '("build" "-L" "modules" "-f" "netboot.scm")
                      (list "system" "image" "-t" "iso9660" "-L" "modules"
                            (string-append variant ".scm")))
                  (build-options)
                  (if (dry-build?)
                      '()
                      (list (string-append "--root=" iso)))))))

(define-command (build-iso-command variants)
  ((invoke "build-iso")
   (category 'deployment)
   (synopsis "Build installer ISOs")
   (help "[VARIANTS] ...
Build the installer ISOs, or only those in VARIANTS (live, netboot, offline),
saving the results under dist/.  Only committed changes reach the systems that
an ISO installs."))
  (let ((unknown (filter (lambda (variant)
                           (not (member variant %images)))
                         variants)))
    (if (null? unknown)
        (let loop ((variants (if (null? variants) %images variants)))
          (match variants
            (() #t)
            ((variant . rest)
             (and (build-image variant) (loop rest)))))
        (begin
          (format (current-error-port) "build-iso: unknown ISO: ~a~%"
                  (string-join unknown))
          #f))))

;; These two change the computer that runs them, so they use its own Guix: the
;; pinned one lacks the praxis channel, which the new system would then lack too.

(define-command (reconfigure-os-command arguments)
  ((invoke "reconfigure-os")
   (category 'deployment)
   (synopsis "Apply this copy of the repository to the system")
   (help "[OPTIONS]... [FILE]
Reconfigure this computer with FILE, /etc/config.scm by default, taking the
Praxis modules from this copy of the repository.  It needs sudo."))
  (apply run "sudo"
         (append (guix-command "guix")
                 '("system" "reconfigure" "-L" "modules")
                 (substitute-options)
                 (if (null? arguments) '("/etc/config.scm") arguments))))

(define-command (reconfigure-home-command arguments)
  ((invoke "reconfigure-home")
   (category 'deployment)
   (synopsis "Apply this copy of the repository to the home environment")
   (help "[OPTIONS]... [FILE]
Reconfigure your home environment with FILE,
~/.config/guix/guix-home-config.scm by default."))
  (guix (append '("home" "reconfigure" "-L" "modules")
                (substitute-options)
                (if (null? arguments)
                    (list (string-append
                           (getenv "HOME")
                           "/.config/guix/guix-home-config.scm"))
                    arguments))
        #:default "guix"))

;; The shell keeps the output of Guix, the directory, apart from its messages,
;; which `popen' would capture with it.
(define (test-menu tests)
  "Build the menu of the installer and its lists, and run TESTS on them."
  (apply run "sh" "-ec" "\
tests=$1; shift
data=$(\"$@\")
INSTALLER_DATA=$data exec python3 tests/menu.py $tests"
         "sh" (string-join tests)
         (append (guix-command %pinned-guix)
                 '("build" "-L" "modules")
                 (substitute-options)
                 '("-f" "installer/data.scm"))))

(define-command (test-command tests)
  ((invoke "test")
   (category 'development)
   (synopsis "Check the scripts and the menu of the installer")
   (help "[TEST]...
Run shellcheck on the scripts, then the tests of the menu, or only TEST."))
  (and (run "sh" "-c"
            "shellcheck install.sh modules/praxis/*.sh netboot/*.sh tests/*.sh")
       (test-menu tests)))

(define-command (update-command _)
  ((invoke "update")
   (category 'development)
   (synopsis "Raise the pinned channels")
   (help "
Raise the commits pinned in .guix-channel to ones a few days old."))
  (run "python3" ".github/update-channels.py"))

(define %variables
  (configuration
   (variables
    (list (variable
           (name "GUIX")
           (value #f)
           (hint "command that runs Guix, instead of the pinned one"))
          (variable
           (name "URL")
           (value #f)
           (hint "substitute servers, separated by spaces"))))))

(blueprint
 (configuration %variables)
 (commands
  (list build-os-command
        build-home-command
        deploy-os-command
        build-iso-command
        reconfigure-os-command
        reconfigure-home-command
        test-command
        update-command)))
