;;; SPDX-License-Identifier: GPL-3.0-or-later
;;;
;;; The choices that the installer offers.  data.scm hands them to its menu, and
;;; offline.scm puts what they need on the offline ISO.  (praxis system) implements
;;; them.

(define-module (installer choices)
  #:use-module (ice-9 match)
  #:use-module (praxis desktops)                ;in ../modules
  #:use-module (srfi srfi-1)
  #:export (%choices
            offline-choices))

;; Each kind: its name, and the value and description of its choices.  The offline
;; ISO lacks those marked with `network'.  installer/menu/answers.c has the rules
;; for which ones fit together.
(define %choices
  `(("desktop"
     ,@(map (match-lambda
              ((name description . _) (list name description)))
            %desktop-table))
    ("root-type"
     ("ext4" "simple and well tested")
     ("btrfs" "compresses files")
     ;; ZFS is compiled before the installation.
     ("zfs" "experimental: the system on ZFS too; takes longer" network))
    ("home"
     ("zfs" "own ZFS pool: compression, checksums and snapshots")
     ("root" "in the system partition, without ZFS"))
    ("login-screen"
     ("none" "log in as text, then start the desktop by hand")
     ("gdm" "from GNOME")
     ("sddm" "from KDE Plasma")
     ("lightdm" "light, for any desktop")
     ("tuigreet" "greetd, in text mode, for any desktop"))
    ("kernel"
     ("linux-lts" "long-term support, recommended")
     ("linux" "newest, for new hardware")
     ("linux-6.12" "older long-term support")
     ("linux-libre-lts" "only free software; no NVIDIA driver, less Wi-Fi")
     ;; There are no prebuilt packages of these.
     ("linux-cachyos" "tuned for speed; compiled here, takes hours" network)
     ("linux-hardened" "harder to attack; compiled here, takes hours" network))
    ("encryption"
     ("standard" "AES-256; the passphrase also opens the ZFS pools")
     ("strong" "AES-256, and much harder to guess; slower start")
     ("none" "anyone with the disks can read your files"))
    ("graphics"
     ("nvidia" "NVIDIA, proprietary driver")
     ("nvidia-open" "NVIDIA, open kernel module; RTX 50 series needs it")
     ("mesa" "AMD, Intel, virtual machines, or NVIDIA with nouveau"))
    ("audio"
     ("pipewire" "recommended")
     ("pulseaudio" "the older sound server")
     ("none" "no sound server"))
    ("feature"
     ;; Steam may not be shared, and needs the Internet anyway.
     ("gaming" "Steam, Wine, MangoHud and GameMode" network)
     ("fonts" "fonts for most languages, and emoji")
     ("firewall" "refuse incoming connections, except SSH")
     ("zram" "compressed swap in memory")
     ("bluetooth" "Bluetooth devices")
     ("printing" "printers")
     ("power" "power profiles, mostly for laptops")
     ("ssh" "remote login with SSH keys")
     ("cleanup" "delete versions of the system older than a month")
     ("snapshots" "hourly copies of /home for a week; needs ZFS for /home"))))

(define (offline-choices kind)
  "Return the values of KIND that the offline ISO offers."
  (filter-map (match-lambda
                ((_ _ 'network) #f)
                ((value _) value))
              (assoc-ref %choices kind)))
