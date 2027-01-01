;; Another computer that runs Praxis, updated from this one over SSH:
;;
;;   blue deploy-os
;;
;; Copy this file to deploy/NAME.scm, which git ignores, and the computer's
;; /etc/config.scm to deploy/NAME/config.scm, and load that below.  The computer
;; needs the "ssh" feature, your public key in ~/.ssh/authorized_keys of the user
;; below, and this user needs sudo without a password, as set here.

(use-modules (gnu)
             (gnu machine)
             (gnu machine ssh)
             (praxis system))

(define base
  (load "config.scm"))                  ;"NAME/config.scm" in deploy/

(list (machine
       (environment managed-host-environment-type)
       (operating-system
         (operating-system
           (inherit base)
           (sudoers-file (plain-file "sudoers" "\
root ALL=(ALL) ALL
%wheel ALL=(ALL) ALL
user ALL=(ALL) NOPASSWD: ALL
"))))
       (configuration (machine-ssh-configuration
                       (host-name "192.168.1.20")
                       (system "x86_64-linux")
                       (user "user")))))
