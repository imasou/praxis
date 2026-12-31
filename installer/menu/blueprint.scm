;;; SPDX-License-Identifier: GPL-3.0-or-later
;;;
;;; How BLUE builds the menu of the installer: as one static program.  musl
;;; keeps it small, and its crypt() needs no other library.

(use-modules (blue stencils c)
             (blue types blueprint))

(blueprint
 (buildables
  (list
   (c-binary
    (toolchain "musl-gcc")
    (cppflags '("-D_GNU_SOURCE"))
    (cflags '("-std=gnu11" "-Wno-missing-field-initializers"))
    (shared? #f)
    (ldflags '("-s"))
    (inputs '("menu.c" "screens.c" "answers.c" "machine.c" "sexp.c" "fuzzy.c"
              "tui.c" "util.c"))
    (outputs "menu")))))
