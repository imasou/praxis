;;; SPDX-License-Identifier: GPL-3.0-or-later
;;;
;;; The menu of the installer and the lists that it offers, as one directory.
;;; Included in the live ISO by live.scm.  Build it from the repository with:
;;;
;;;   guix build -L modules -f installer/data.scm

(use-modules (gnu packages)                     ;fold-packages
             (gnu packages base)                ;tzdata
             (gnu packages guile)
             (gnu packages musl)
             (gnu packages xorg)                ;xkeyboard-config, console-setup
             (gnu system locale)                ;glibc-supported-locales
             (guix build-system gnu)
             (guix gexp)
             (guix git-download)
             ((guix licenses) #:select (gpl3+))
             (guix packages)
             ((guix utils) #:select (current-source-directory version>?))
             (ice-9 match)
             (srfi srfi-1))

(add-to-load-path (string-append (current-source-directory) "/.."))
(use-modules (installer choices))

;;; Guix has no package of BLUE yet.  It is pinned because blueprints may have
;;; to change with it, and it runs from its source, so nothing of it is built.
(define blue
  (let ((commit "61718abba093eec4871dcd45486edf6452c7e13c"))
    (origin
      (method git-fetch)
      (uri (git-reference
            (url "https://codeberg.org/lapislazuli/blue")
            (commit commit)))
      (file-name (git-file-name "blue" (string-take commit 7)))
      (sha256
       (base32 "0r2f7fq232207rppgiilalz29ld3xzzir7bhyfh43vw2qrqg0cvg")))))

(define installer-menu
  (package
    (name "praxis-installer-menu")
    (version "1")
    (source (local-file "menu" "praxis-installer-menu-source"
                        #:recursive? #t
                        #:select? (lambda (file stat)
                                    ;; Not a program built by hand.
                                    (or (eq? 'directory (stat:type stat))
                                        (string=? "blueprint.scm" (basename file))
                                        (string-suffix? ".c" file)
                                        (string-suffix? ".h" file)))))
    (build-system gnu-build-system)
    (arguments
     (list #:tests? #f                          ;see tests/menu.py
           #:phases
           #~(let ((blue (lambda arguments
                           (apply invoke "guile" "--no-auto-compile"
                                  "-e" "main" "-s" #+(file-append blue "/blue/blue")
                                  arguments))))
               (modify-phases %standard-phases
                 (replace 'configure
                   (lambda _
                     (setenv "BLUE_EMBEDDED" #+blue)
                     (setenv "GUILE_AUTO_COMPILE" "0")
                     (blue "configure")))
                 (replace 'build
                   (lambda _ (blue "build")))
                 (replace 'install
                   (lambda _
                     (install-file "menu" (string-append #$output "/bin"))))))))
    (native-inputs (list guile-3.0 musl))
    (home-page "https://github.com/imasou/praxis")
    (synopsis "Menu of the Praxis installer")
    (description "This program asks what the Praxis installer has to know.")
    (license gpl3+)))

(define (tab-separated lines)
  "Return LINES, lists of strings, as text."
  (define (clean field)
    (string-map (lambda (character)
                  (if (char-set-contains? char-set:iso-control character)
                      #\space
                      character))
                field))
  (string-concatenate
   (map (lambda (fields)
          (string-append (string-join (map clean fields) "\t") "\n"))
        lines)))

(define %package-lines
  (map (match-lambda
         ((name version synopsis) (list name version (or synopsis ""))))
       (sort (fold-packages (lambda (package result)
                              (cons (list (package-name package)
                                          (package-version package)
                                          (package-synopsis package))
                                    result))
                            '())
             (match-lambda*
               (((a a-version . _) (b b-version . _))
                (if (string=? a b)
                    (version>? a-version b-version)
                    (string<? a b)))))))

(define %choice-lines
  (append-map (match-lambda
                ((kind . choices)
                 (map (match-lambda
                        ((value text . marks)
                         (list kind value
                               (if (memq 'network marks) "network" "") text)))
                      choices)))
              %choices))

(file-union "installer-data"
            `(("menu" ,(file-append installer-menu "/bin/menu"))
              ("choices" ,(plain-file "choices" (tab-separated %choice-lines)))
              ("packages" ,(plain-file "packages" (tab-separated %package-lines)))
              ("zone.tab" ,(file-append tzdata "/share/zoneinfo/zone.tab"))
              ("iso3166.tab"
               ,(file-append tzdata "/share/zoneinfo/iso3166.tab"))
              ("xkb" ,(file-append xkeyboard-config "/share/X11/xkb"))
              ("ckbcomp" ,(file-append console-setup "/bin/ckbcomp"))
              ("locales.scm" ,(glibc-supported-locales))))
