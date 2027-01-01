;;; SPDX-License-Identifier: GPL-3.0-or-later
;;;
;;; The tools for working on this repository:
;;;   guix time-machine -C channels.scm -- shell -m manifest.scm

(use-modules (gnu packages)
             (gnu packages bash)
             (gnu packages guile)
             (guix build-system gnu)
             (guix gexp)
             (guix git-download)
             ((guix licenses) #:select (lgpl3+))
             (guix packages)
             (guix profiles))

;; Guix has no package of BLUE yet.  It is pinned because the blueprint may have
;; to change with it, and it builds itself.  It fails on guile-3.0.
(define blue
  (let ((commit "61718abba093eec4871dcd45486edf6452c7e13c"))
    (package
      (name "blue")
      (version (git-version "0" "0" commit))
      (source (origin
                (method git-fetch)
                (uri (git-reference
                      (url "https://codeberg.org/lapislazuli/blue")
                      (commit commit)))
                (file-name (git-file-name name version))
                (sha256
                 (base32
                  "0r2f7fq232207rppgiilalz29ld3xzzir7bhyfh43vw2qrqg0cvg"))))
      (build-system gnu-build-system)
      (arguments
       (list
        #:tests? #f
        #:phases
        #~(let ((blue (lambda arguments
                        (apply invoke "guile" "--no-auto-compile"
                               "-e" "main" "-s"
                               (string-append (getcwd) "/blue/blue")
                               arguments))))
            (modify-phases %standard-phases
              (replace 'configure
                (lambda _
                  (setenv "BLUE_EMBEDDED" (getcwd))
                  (setenv "GUILE_AUTO_COMPILE" "0")
                  (blue "configure" (string-append "--prefix=" #$output))))
              (replace 'build
                (lambda _ (blue "build")))
              (replace 'install
                (lambda _ (blue "install")))))))
      (inputs (list bash-minimal guile-3.0-latest))
      (home-page "https://codeberg.org/lapislazuli/blue")
      (synopsis "Build system written in Guile")
      (description "BLUE builds projects and runs their commands, which a
blueprint.scm file describes.")
      (license lgpl3+))))

(concatenate-manifests
 (list (packages->manifest (list blue))
       (specifications->manifest
        '("git-minimal" "python" "shellcheck"))))
