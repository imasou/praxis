;;; SPDX-License-Identifier: GPL-3.0-or-later
;;;
;;; ZFS for the kernel of the live system, which install.sh builds for a ZFS root.

(use-modules (gnu packages file-systems)        ;zfs
             (gnu services)
             (nongnu packages linux))           ;linux-lts, as in live.scm

((@@ (gnu services) package-for-kernel) linux-lts zfs)
