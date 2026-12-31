;;; SPDX-License-Identifier: GPL-3.0-or-later
;;;
;;; The desktops that /etc/config.scm and the installer offer.  (praxis system),
;;; (praxis home) and installer/choices.scm read this table, so it holds only
;;; strings: nothing here may look up a package.

(define-module (praxis desktops)
  #:use-module (ice-9 match)
  #:export (%desktop-table
            desktop-packages
            desktop-session))

;; Each entry: the name, its description in the installer, the command that
;; `startx' runs for it, and its packages.  Without a command, `startx' opens a
;; terminal.  (praxis system) adds the services of the desktop environments, and
;; the session of glasses.
(define %desktop-table
  '(("glasses" "tiling window manager with the stream compositor, X11"
     "glasses-session" "glasses" "stream" "wezterm" "dmenu")
    ("none" "no desktop, only a terminal" #f)
    ("gnome" "GNOME, a complete desktop" #f)
    ("plasma" "KDE Plasma, a complete desktop" "startplasma-x11")
    ("xfce" "Xfce, a light desktop" "startxfce4")
    ("mate" "MATE, a traditional desktop" "mate-session")
    ("lxqt" "LXQt, a light desktop" "startlxqt")
    ("enlightenment" "Enlightenment, a light desktop" "enlightenment_start")
    ("hyprland" "tiling window manager, Wayland" #f
     "hyprland" "kitty" "fuzzel" "waybar")
    ("niri" "scrolling window manager, Wayland" #f
     "niri" "alacritty" "fuzzel" "waybar")
    ("river" "tiling window manager, Wayland" #f
     "river" "foot" "fuzzel" "waybar" "xdg-desktop-portal-wlr")
    ("sway" "tiling window manager, Wayland; not for NVIDIA" #f
     "sway" "foot" "fuzzel" "waybar" "xdg-desktop-portal-wlr")
    ("labwc" "stacking window manager, Wayland" #f
     "labwc" "foot" "fuzzel" "waybar" "xdg-desktop-portal-wlr")
    ("i3" "tiling window manager, X11" "i3"
     "i3-wm" "i3status" "dmenu" "alacritty")
    ("awesome" "tiling window manager, X11" "awesome"
     "awesome" "dmenu" "alacritty")
    ("bspwm" "tiling window manager, X11" "bspwm"
     "bspwm" "sxhkd" "dmenu" "alacritty")
    ("qtile" "tiling window manager, X11" "qtile start"
     "qtile" "dmenu" "alacritty")
    ("openbox" "stacking window manager, X11" "openbox-session"
     "openbox" "dmenu" "alacritty")))

(define (desktop-packages desktop)
  "Return the names of the packages of DESKTOP, or #f if it is not known."
  (match (assoc-ref %desktop-table desktop)
    ((_ _ . packages) packages)
    (#f #f)))

(define (desktop-session desktop)
  "Return the command that `startx' runs for DESKTOP."
  (match (assoc-ref %desktop-table desktop)
    ((_ (? string? command) . _) command)
    (_ "alacritty")))
