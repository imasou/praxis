#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the menu of the installer, without a real terminal or disks.

Usage, from the repository:

  export INSTALLER_DATA=$(guix build -L modules -f installer/data.scm)
  python3 tests/menu.py [TEST...]

MENU names another build of the program to check.  SCREENS names a directory that
receives the screens which the tests see.
"""

import codecs
import fcntl
import os
import pty
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.environ["INSTALLER_DATA"]
MENU = os.environ.get("MENU", f"{DATA}/menu")
ESP = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b"
GIB = 1 << 30

UP, DOWN, PAGE_DOWN = "\033[A", "\033[B", "\033[6~"
ENTER, ESCAPE, TAB, BACKSPACE, CLEAR = "\r", "\033", "\t", "\x7f", "\x15"


def device(name, gib, kind="disk", parent="", **more):
    values = dict(NAME=name, KNAME=name, PKNAME=parent, PATH=f"/dev/{name}",
                  SIZE=str(gib * GIB), MODEL="", TYPE=kind, RO="0", FSTYPE="",
                  LABEL="", PARTTYPE="", PTTYPE="gpt", MOUNTPOINTS="", HOTPLUG="0")
    values.update(more)
    return " ".join(f'{key}="{value}"' for key, value in values.items())


# Names that no machine has, so that no path leads to a real disk.
DISKS = [
    device("tsta", 100, MODEL="Test\\x20disk"),
    device("tstd", 200, LABEL="caf\\xc3\\xa9\\x1b[31m"),
    device("tstd1", 1, "part", "tstd", PARTTYPE=ESP, FSTYPE="vfat"),
    device("tstd2", 50, "part", "tstd", FSTYPE="ntfs", LABEL="Windows"),
    device("tstd3", 50, "part", "tstd"),
    device("tstd4", 20, "part", "tstd"),
    device("tstb", 10), device("tstc", 10),
    # None of these is free:
    device("live", 100, FSTYPE="iso9660"),
    device("used", 100),
    device("used1", 90, "part", "used", FSTYPE="crypto_LUKS"),
    device("dm-0", 90, "crypt", "used1", NAME="root", PATH="/dev/mapper/root",
           MOUNTPOINTS="/home\\x0a/"),
    device("swap", 100, MOUNTPOINTS="[SWAP]"),
    device("locked", 100, RO="1"), device("small", 0), device("zram0", 100),
    device("sr0", 100, "rom"),
]
STICK = [device("stick", 8, HOTPLUG="1", MODEL="Stick"),
         device("stick1", 8, "part", "stick", FSTYPE="vfat", HOTPLUG="1")]


class Screen:
    """The part of a terminal that the menu uses."""

    def __init__(self, rows, columns):
        self.rows, self.columns = rows, columns
        self.cells = [[" "] * columns for _ in range(rows)]
        self.row = self.column = 0
        self.rest, self.decoder = "", codecs.getincrementaldecoder("utf-8")()

    def feed(self, data):
        text = self.rest + self.decoder.decode(data)
        self.rest = ""
        position = 0
        pattern = re.compile(r"\033(?:\[([?0-9;]*)([A-Za-z])|\]R|\]P[0-9a-fA-F]{7})")
        while position < len(text):
            if text[position] == "\033":
                match = pattern.match(text, position)
                if not match:
                    if len(text) - position > 20:
                        raise AssertionError(f"unknown: {text[position:][:20]!r}")
                    self.rest = text[position:]
                    return
                position = match.end()
                if match[2]:
                    self.control(match[2], match[1])
                continue
            if text[position] in "\r\n":
                if text[position] == "\r":
                    self.column = 0
                else:
                    self.row = min(self.row + 1, self.rows - 1)
            else:
                assert text[position].isprintable(), repr(text[position])
                if self.column < self.columns:
                    self.cells[self.row][self.column] = text[position]
                self.column += 1
            position += 1

    def control(self, command, arguments):
        numbers = [int(number or 0) for number in arguments.strip("?").split(";")]
        if command == "H":
            self.row = max(numbers[0], 1) - 1
            self.column = (numbers[1] if len(numbers) > 1 else 1) - 1
            assert self.row < self.rows, "outside of the screen"
        elif command == "C":
            self.column += max(numbers[0], 1)
        elif command == "K":
            self.cells[self.row][self.column:] = [" "] * (self.columns - self.column)
        elif command == "J":
            self.cells = [[" "] * self.columns for _ in range(self.rows)]
        else:
            assert command in "mhl", command

    def text(self):
        return "\n".join("".join(row).rstrip() for row in self.cells)


class Machine:
    """A root directory and commands for the menu."""

    def __init__(self, devices, offline=False):
        self.root = tempfile.mkdtemp(prefix="menu-")
        self.results = f"{self.root}/results"
        for name in "results", "bin", "etc", "stick", "media", "var/lib/connman":
            os.makedirs(f"{self.root}/{name}")
        if offline:
            open(f"{self.root}/etc/praxis-offline", "w").close()
        self.set_devices(devices)
        self.command("lsblk", f"cat {self.root}/lsblk")
        self.command("loadkeys", f"cat > {self.root}/keymap")
        self.command("connmanctl", f'[ "$1" != services ] || cat <<EOF\n{SERVICES}EOF')
        self.command("cfdisk", f"echo {self.root}/cfdisk-ran; touch {self.root}/edited")
        self.command("udevadm", "true")
        self.command("mount", f'echo "$*" > {self.root}/mounted; rmdir "$4" && '
                              f'ln -s {self.root}/stick "$4"')
        self.command("umount", 'rm "$1" && mkdir "$1"')

    def set_devices(self, devices):
        with open(f"{self.root}/lsblk", "w", encoding="ascii") as file:
            file.write("".join(f"{line}\n" for line in devices))

    def command(self, name, script):
        path = f"{self.root}/bin/{name}"
        with open(path, "w", encoding="utf-8") as file:
            file.write(f"#!/bin/sh\n{script}\n")
        os.chmod(path, 0o755)

    def environment(self):
        return dict(os.environ, INSTALLER_ROOT=self.root, TERM="linux",
                    PATH=f"{self.root}/bin:{os.environ['PATH']}")

    def read(self, name):
        with open(f"{self.results}/{name}", encoding="utf-8") as file:
            return file.read()

    def write(self, name, text):
        path = f"{self.root}/{name}"
        with open(path, "w", encoding="utf-8") as file:
            file.write(text)
        return path


SERVICES = """\
*AO Wired                ethernet_525400123456_cable
*A  Home Net             wifi_001122334455_486f6d65204e6574_managed_psk
    cafe                 wifi_001122334455_63616665_managed_none
                         wifi_001122334455_hidden_managed_psk
"""

with open(f"{HERE}/answers.scm", encoding="utf-8") as answers_file:
    ANSWERS = answers_file.read().replace("/dev/vd", "/dev/tst")
with open(f"{HERE}/credentials.scm", encoding="utf-8") as credentials_file:
    CREDENTIALS = credentials_file.read()


def change(text, key, value):
    """Replace the line of KEY in a file of settings, or add one."""
    entry = f"({key} . {value})"
    changed, count = re.subn(rf"(?m)^([( ])\({re.escape(key)} .*?\)(?=\)?$)",
                             lambda match: match[1] + entry, text)
    if not count:
        changed = re.sub(r"\)\s*$", lambda _: f"\n {entry})\n", text)
    return changed


class Case(unittest.TestCase):
    def machine(self, *arguments, **options):
        machine = Machine(*arguments or (DISKS,), **options)
        self.addCleanup(shutil.rmtree, machine.root)
        return machine


class Unattended(Case):
    def install(self, answers=ANSWERS, credentials=CREDENTIALS, machine=None):
        """Return the problems, or None if there are none."""
        machine = machine or self.machine()
        process = subprocess.run(
            [MENU, "--unattended", "--answers", machine.write("answers", answers),
             f"--credentials={machine.write('credentials', credentials)}",
             machine.results],
            env=machine.environment(), stdin=subprocess.DEVNULL, timeout=60,
            capture_output=True, text=True, check=False)
        self.last = machine
        self.assertEqual(process.stdout, "")
        if process.returncode == 0:
            self.assertEqual(process.stderr, "")
            return None
        self.assertEqual(process.returncode, 2, process.stderr)
        self.assertEqual(os.listdir(machine.results), [])
        return process.stderr.splitlines()

    def check(self, count, key=None, value=None, **changes):
        answers = change(ANSWERS, key, value) if key else ANSWERS
        for name, other in changes.items():
            answers = change(answers, name.replace("_", "-"), other)
        found = self.install(answers) or []
        self.assertEqual(len(found), count, (key, value, changes, found))

    def test_results(self):
        self.assertIsNone(self.install(
            credentials=change(CREDENTIALS, "wifi", '"caf\u00e9" . "a b\\\\"')
            .replace('(wifi . "', '(wifi "')))
        self.assertEqual(self.last.read("plan.sh"), """\
SYSTEM_DISK=/dev/tsta
ROOT_GIB=60
ESP=
ROOT=
HOME_PARTITION=
ROOT_TYPE=ext4
HOME_ON=zfs
ENCRYPT=strong
STORAGE_DISKS=(/dev/tstb /dev/tstc)
STORAGE_LAYOUT=mirror
""")
        self.assertEqual(self.last.read("settings.scm"), """\
;; Settings for /etc/config.scm.
((host-name . "testhost")
 (timezone . "America/New_York")
 (locale . "de_DE.utf8")
 (keyboard-layout "us" "altgr-intl")
 (desktop . "xfce")
 (login-screen . "tuigreet")
 (kernel . "linux")
 (graphics . "mesa")
 (audio . "pipewire")
 (features "firewall" "zram" "ssh" "cleanup")
 (packages "htop")
 (users ((name . "alice") (comment . "Alice Example") (admin? . #t))
        ((name . "bob") (comment . "") (admin? . #f))))
""")
        self.assertRegex(self.last.read("shadow"),
                         r"\Aroot:!:\d+::::::\nalice:\$6\$testalice\$[^:]+:\d+::::::\n"
                         r"bob:\$6\$testbob\$[^:]+:\d+::::::\n\Z")
        self.assertEqual(self.last.read("passphrase"), "correct horse")
        self.assertEqual(self.last.read("wifi.nmconnection"), """\
[connection]
id=caf\u00e9
type=wifi

[wifi]
mode=infrastructure
ssid=99;97;102;195;169;

[wifi-security]
key-mgmt=wpa-psk
psk=a\\sb\\\\

[ipv4]
method=auto

[ipv6]
method=auto
""")
        modes = {name: os.stat(f"{self.last.results}/{name}").st_mode & 0o777
                 for name in os.listdir(self.last.results)}
        self.assertEqual(modes, {"settings.scm": 0o644, "plan.sh": 0o600,
                                 "passphrase": 0o400, "shadow": 0o600,
                                 "wifi.nmconnection": 0o600})

    def test_example_answers(self):
        """The other files of answers have no problem but their disks."""
        for name in "answers-beside", "answers-offline", "answers-zfs":
            with open(f"{HERE}/{name}.scm", encoding="utf-8") as file:
                text = file.read().replace("/dev/vda3", "/dev/tstd3")
            text = text.replace("/dev/vda1", "/dev/tstd1")
            text = text.replace("/dev/vda", "/dev/tsta")
            self.assertIsNone(self.install(text), name)

    def test_nothing_chosen(self):
        self.assertGreaterEqual(len(self.install("()", "()")), 3)

    def test_wrong_values(self):
        for key, value in {
                "host-name": '"-x"', "timezone": '"Mars/Base"', "locale": '"de_DE"',
                "keyboard-layout": '("us" "nope")', "users": "()",
                "desktop": '"windows"', "login-screen": '"xdm"', "audio": '"oss"',
                "features": '("firewall" "nope")', "kernel": '"linux-zen"',
                "packages": '("htop" "no-such-package")', "encryption": '"weak"',
                "root-type": '"fat"', "home": '"tmpfs"'}.items():
            with self.subTest(key):
                answers = change(ANSWERS, key, value)
                if key == "users":
                    answers = re.sub(r" \(users.*?\(admin\? \. #f\)\)\)", " (users)",
                                     ANSWERS, flags=re.S)
                self.assertEqual(len(self.install(answers)), 1, key)

    def test_disks(self):
        for value in ('"/dev/nope"', '"/dev/live"', '"/dev/used"', '"/dev/swap"',
                      '"/dev/locked"', '"/dev/small"', '"/dev/zram0"', '"/dev/sr0"',
                      '"/dev/used1"', '"/dev/tstd1"', '""', "#f", '"/dev/tstb"'):
            with self.subTest(value):
                self.assertTrue(self.install(change(ANSWERS, "system-disk", value)))
        for value in 39, 90, 95, -1:
            self.check(1, "root-size", value)
        for value in 40, 89:
            self.check(0, "root-size", value)
        for value in '("/dev/tstb" "/dev/tstb")', '("/dev/nope" "/dev/tstc")', \
                     '("/dev/tsta" "/dev/tstc")':
            self.check(1, "storage-disks", value)
        self.check(1, "storage-layout", "#f")
        self.check(1, "storage-layout", '"raidz1"')
        # Without ZFS, the size of the system partition does not matter.
        self.check(0, home='"root"', root_size=90)

    def test_zfs_root(self):
        def zfs(count, **changes):
            self.check(count, root_type='"zfs"', **{"encryption": '"standard"', **changes})
        zfs(0)
        zfs(0, root_size=150)           # /home shares the pool with the system
        zfs(0, encryption='"none"')
        zfs(1, encryption='"strong"')
        zfs(1, home='"root"')
        zfs(1, system_disk="#f", partitions='((esp . "/dev/tstd1") '
            '(root . "/dev/tstd2") (home . "/dev/tstd3"))')

    def test_links_to_disks(self):
        machine = self.machine([line.replace("/dev/tsta", "/dev/null")
                                for line in DISKS])
        os.symlink("/dev/null", f"{machine.root}/link")
        self.assertIsNone(self.install(
            change(ANSWERS, "system-disk", f'"{machine.root}/link"'),
            machine=machine))
        self.assertIn("SYSTEM_DISK=/dev/null\n", machine.read("plan.sh"))

    def test_partitions(self):
        def partitions(esp, root, home):
            home = f'"/dev/tstd{home}"' if home else "#f"
            return f'((esp . "/dev/tstd{esp}") (root . "/dev/tstd{root}") (home . {home}))'

        for count, chosen, home in ((0, (1, 2, 3), "zfs"), (0, (1, 2, None), "root"),
                                    (1, (1, 4, 3), "zfs"), (1, (1, 2, None), "zfs"),
                                    (1, (1, 2, 2), "zfs"), (1, (3, 2, 4), "zfs"),
                                    (1, (1, 9, 3), "zfs")):
            self.check(count, partitions=partitions(*chosen), system_disk="#f",
                       home=f'"{home}"')
        self.check(1, partitions=partitions(1, 2, 3), system_disk="#f",
                   storage_disks='("/dev/tstd" "/dev/tstb")')
        self.assertIsNone(self.install(change(change(
            ANSWERS, "partitions", partitions(1, 2, 3)), "system-disk", "#f")))
        self.assertIn("SYSTEM_DISK=\nROOT_GIB=60\nESP=/dev/tstd1\nROOT=/dev/tstd2\n"
                      "HOME_PARTITION=/dev/tstd3\n", self.last.read("plan.sh"))

    def test_passphrases(self):
        for value in "#f", '"short"', '"Z\u00fcrich 1234"', '"tab\\there-too"':
            self.assertEqual(len(self.install(credentials=change(
                CREDENTIALS, "disk-passphrase", value))), 1, value)
        for value in "~!@#$%^&*()_+{}|", "UPPER lower 09 []\\":
            text = value.replace("\\", "\\\\")
            self.assertIsNone(self.install(credentials=change(
                CREDENTIALS, "disk-passphrase", f'"{text}"')))
            self.assertEqual(self.last.read("passphrase"), value)
        self.assertIsNone(self.install(
            change(ANSWERS, "encryption", '"none"'),
            change(CREDENTIALS, "disk-passphrase", "#f")))
        self.assertIn("ENCRYPT=\n", self.last.read("plan.sh"))

    def test_users(self):
        for name in ("jos\u00e9", "root", "lightdm", "guixbuilder01", "-x", "Alice",
                     "a b", "", "a:b", "x" * 32):
            self.assertTrue(self.install(ANSWERS.replace('"alice"', f'"{name}"'),
                                         CREDENTIALS.replace('"alice"', f'"{name}"')),
                            name)
        self.assertTrue(self.install(ANSWERS.replace("Alice Example", "a:b")))
        self.assertTrue(self.install(ANSWERS.replace("Alice Example", "a\\nb")))
        self.assertTrue(self.install(ANSWERS.replace("bob", "alice")))
        self.assertTrue(self.install(credentials=CREDENTIALS.replace("bob", "eve")))
        self.assertTrue(self.install(credentials=CREDENTIALS.replace("$6$testbob", "a:b")))
        self.assertTrue(self.install(ANSWERS.replace("#t", "#f")))
        accented = ANSWERS.replace("Alice Example", "Jos\u00e9 \\\"M\\\" M\\xfcller")
        self.assertIsNone(self.install(accented))
        self.assertIn('"Jos\u00e9 \\"M\\" M\u00fcller"', self.last.read("settings.scm"))

    def test_combinations(self):
        self.check(1, desktop='"sway"', graphics='"nvidia"')
        self.check(1, kernel='"linux-libre-lts"', graphics='"nvidia-open"')
        self.check(0, kernel='"linux-libre-lts"')
        self.check(1, desktop='"none"', login_screen='"gdm"')
        self.check(0, desktop='"none"')

    def test_packages(self):
        version = subprocess.run(["grep", "-m1", "-P", "^htop\t", f"{DATA}/packages"],
                                 capture_output=True, text=True,
                                 check=True).stdout.split("\t")[1]
        major = version.split(".")[0]
        self.check(0, "packages", f'("htop@{version}" "htop@{major}")')
        self.check(2, "packages", '("htop@99" "htop@")')

    def test_offline(self):
        machine = self.machine(DISKS, offline=True)
        for key, value in ("features", '("gaming")'), ("kernel", '"linux-cachyos"'):
            self.assertEqual(len(self.install(change(ANSWERS, key, value),
                                              machine=machine)), 1)
        self.assertIsNone(self.install(re.sub(r" \(features .*\n", "", ANSWERS),
                                       machine=machine))
        self.assertIn('(features "firewall" "zram" "fonts" "cleanup")',
                      machine.read("settings.scm"))

    def test_graphics(self):
        for ids, driver in (((), "mesa"), (("0x2684",), "nvidia"),
                            (("0x2b85",), "nvidia-open"),
                            (("0x1f08", "0x2f04"), "nvidia-open")):
            machine = self.machine()
            for number, name in enumerate(("0x1002", *ids)):
                path = f"{machine.root}/sys/bus/pci/devices/{number}"
                os.makedirs(path)
                for file, text in (("vendor", "0x10de" if number else "0x1002"),
                                   ("class", "0x030000"), ("device", name)):
                    with open(f"{path}/{file}", "w", encoding="ascii") as output:
                        output.write(f"{text}\n")
            for value in "#f", None:
                answers = change(ANSWERS, "graphics", value) if value \
                    else re.sub(r" \(graphics .*\n", "", ANSWERS)
                self.assertIsNone(self.install(answers, machine=machine))
                self.assertIn(f'(graphics . "{driver}")', machine.read("settings.scm"))

    def test_broken_files(self):
        for text in ("", "(", ")", "((", "(host-name . ", '((host-name . "x', "x",
                     '((host-name . "\\q"))', "((host-name . 3))", "((host-name))",
                     '((nope . "x"))', "(" * 1000, "((users . 1))",
                     "((users ((name . 1))))", '((root-size . "60"))',
                     "((packages . \"htop\"))", "((partitions (esp . 1)))",
                     '((host-name . "x")) x', "((storage-disks 1))", "(1 2)",
                     '((host-name . "\\xff"))', "((keyboard-layout))"):
            self.assertEqual(len(self.install(text) or []) > 0, True, text)
        self.assertTrue(self.install("; comment\n()"))
        self.assertTrue(self.install(credentials="((user-passwords (1 . 2)))"))

    def test_wrong_arguments(self):
        for arguments in (), ("a", "b"), ("--nope", "a"), ("a", "--answers"):
            self.assertEqual(subprocess.run([MENU, *arguments], check=False,
                                            stdin=subprocess.DEVNULL,
                                            capture_output=True).returncode, 2)


class Terminal:
    """The menu, in a terminal."""

    def __init__(self, machine, *arguments, rows=25, columns=80):
        self.machine, self.shots = machine, 0
        self.screen = Screen(rows, columns)
        self.process, self.terminal = pty.fork()
        if not self.process:
            try:
                os.execve(MENU, [MENU, *arguments, machine.results],
                          machine.environment())
            finally:                    # or the child would run the tests too
                os._exit(127)
        self.resize(rows, columns)
        self.wait("Nothing is erased")

    def resize(self, rows, columns):
        self.screen = Screen(rows, columns)
        fcntl.ioctl(self.terminal, termios.TIOCSWINSZ,
                    struct.pack("HHHH", rows, columns, 0, 0))

    def read(self, timeout):
        if not select.select([self.terminal], [], [], timeout)[0]:
            return False
        try:
            data = os.read(self.terminal, 65536)
        except OSError:
            return False
        self.screen.feed(data)
        return bool(data)

    def wait(self, pattern):
        """Wait until the screen shows PATTERN."""
        deadline = time.time() + 15
        while not re.search(pattern, self.screen.text()):
            if time.time() > deadline:
                raise AssertionError(f"no {pattern!r} in:\n{self.screen.text()}")
            self.read(0.1)
        while self.read(0.03):
            pass
        directory = os.environ.get("SCREENS")
        if directory:
            self.shots += 1
            with open(f"{directory}/{self.process}-{self.shots:02}.txt", "w",
                      encoding="utf-8") as file:
                file.write(self.screen.text())
        return self.screen.text()

    def type(self, *keys):
        for key in keys:
            os.write(self.terminal, key.encode())
            if key == ESCAPE:           # otherwise, it could start a sequence
                time.sleep(0.1)

    def open(self, entry, pattern):
        """Search for ENTRY in the main menu, and open it."""
        self.type(entry)
        self.wait(f"> {entry}")
        self.type(ENTER)
        self.wait(pattern)

    def end(self):
        while self.read(5):
            pass
        return os.waitstatus_to_exitcode(os.waitpid(self.process, 0)[1])

    def kill(self):
        try:
            os.kill(self.process, signal.SIGKILL)
            os.waitpid(self.process, 0)
        except (ProcessLookupError, ChildProcessError):
            pass
        os.close(self.terminal)


MAIN = "Nothing is erased until"


class Interactive(Case):
    def start(self, machine=None, *arguments, **options):
        terminal = Terminal(machine or self.machine(), *arguments, **options)
        self.addCleanup(terminal.kill)
        return terminal

    def start_answered(self, machine=None, **options):
        machine = machine or self.machine()
        return self.start(machine, "--answers", machine.write("answers", ANSWERS),
                          "--credentials", machine.write("credentials", CREDENTIALS),
                          **options)

    def test_whole_installation(self):
        """Answer everything by hand."""
        menu = self.start()
        menu.wait("Disks +not chosen")
        menu.open("install", "Not ready yet")
        menu.wait("- Choose the disk to install on")
        menu.type(ENTER)
        menu.wait(MAIN)

        menu.type(CLEAR)
        menu.open("keyb", "Type the name or the code")
        menu.type("german dead")
        menu.wait(r"(?s)> german dead.*\n +de nodeadkeys +German \(no dead keys\)")
        menu.type(CLEAR, "de nodead", ENTER)
        menu.wait("Keyboard +de nodeadkeys")
        with open(f"{menu.machine.root}/keymap", encoding="latin-1") as keymap:
            self.assertIn("keycode", keymap.read())

        menu.open("disks", "How to use the disks")
        menu.type(ENTER)
        shown = menu.wait("Disk for the system")
        self.assertIn("has: caf\u00e9?[31m, vfat, Windows ntfs", shown)
        for name in "live", "used", "swap", "locked", "small", "zram", "sr0":
            self.assertNotIn(name, shown)
        menu.type("tstd", ENTER)
        menu.wait("from 40 to 189")
        menu.type(CLEAR, "200", ENTER)
        menu.wait("Enter a whole number from 40 to 189")
        menu.type(CLEAR, "70", ENTER)
        shown = menu.wait("More disks for storage")
        self.assertNotIn("/dev/tstd", shown)
        menu.type(TAB)
        menu.wait("1 chosen")
        menu.type(" ")
        menu.wait("2 chosen")
        menu.type(ENTER)
        menu.wait("How to combine")
        menu.type("none", ENTER)
        menu.wait(r"/dev/tstd, 70 GiB for the system; storage: 2 disks \(none\)")

        menu.open("encr", "How to encrypt")
        menu.type("strong", ENTER)
        menu.wait("512 MiB")
        menu.type(ENTER)
        menu.wait("This passphrase unlocks")
        menu.type("short", ENTER)
        menu.wait("at least 8 characters")
        menu.type("er pass", ENTER)
        menu.wait("The same again")
        menu.type("other", ENTER)
        menu.wait("differs")
        menu.type(CLEAR, "shorter pass", ENTER)
        shown = menu.wait("Encryption +strong")
        self.assertNotIn("shorter", shown)

        menu.open("host", "Name of this computer")
        menu.type(CLEAR, "my host", ENTER)
        menu.wait("letters, digits and hyphens")
        menu.type("\x17", "\x17", "caf\u00e9", BACKSPACE, "e-1", ENTER)
        menu.wait("Host name +cafe-1")

        for name, kind in ("carol", "Admin"), ("dave", "Normal"):
            menu.open("users", "User name:" if kind == "Admin" else "Choose a user")
            if kind == "Normal":
                menu.type("Add", ENTER)
                menu.wait("User name:")
                menu.type("carol", ENTER)
                menu.wait("exists already")
                menu.type(CLEAR)
            menu.type(name, ENTER)
            menu.wait("Full name")
            menu.type("Car\u00f6l", ENTER)
            menu.wait("What .* may do")
            menu.type(kind, ENTER)
            menu.wait("Password for")
            menu.type(ENTER)
            menu.wait("password is empty")
            menu.type("s\u00e9cret", ENTER)
            menu.wait("The same again")
            menu.type("s\u00e9cret", ENTER)
            menu.wait("Choose a user")
            menu.type(ESCAPE)
            menu.wait(MAIN)

        menu.open("time", "Type a city")
        menu.type("new york")
        menu.wait("America/New_York +United States, Eastern")
        menu.type(ENTER)
        menu.wait("Time zone +America/New_York")
        menu.open("lang", "Language and country")
        menu.type("dech", ENTER)
        menu.wait("Language +de_CH.utf8")
        menu.open("desktop", "Desktop environment")
        menu.type("plasma", ENTER)
        menu.wait(r"(?s)Desktop +plasma\n +Login screen +sddm")
        menu.open("features", "Parts of the system")
        menu.type("steam", TAB, CLEAR, "ssh", TAB, ENTER)
        menu.wait("Features +fonts, firewall, zram, ssh, cleanup")
        menu.open("packages", "Programs for all users")
        menu.type("htop")
        menu.wait(r"(?s)> htop.*?\n +\[ \] htop +Interactive")
        menu.type(TAB, CLEAR, "web browser")
        menu.wait(r"web browser +1 chosen")
        menu.type(ENTER)
        menu.wait("Packages +htop")

        menu.open("install", "All data here will be lost")
        shown = menu.screen.text()
        self.assertRegex(shown, r"/dev/tstd +200 GiB")
        self.assertRegex(shown, r"/dev/tsta +100 GiB")
        menu.type("yes", ENTER)
        menu.wait("Type the word erase")
        menu.type(CLEAR, "erase", ENTER)
        self.assertEqual(menu.end(), 0)
        self.assertIn("SYSTEM_DISK=/dev/tstd\nROOT_GIB=70\n",
                      menu.machine.read("plan.sh"))
        self.assertIn("STORAGE_DISKS=(/dev/tsta /dev/tstb)\nSTORAGE_LAYOUT=none\n",
                      menu.machine.read("plan.sh"))
        self.assertEqual(menu.machine.read("passphrase"), "shorter pass")
        self.assertIn('(comment . "Car\u00f6l") (admin? . #t))\n',
                      menu.machine.read("settings.scm"))
        for line in menu.machine.read("shadow").splitlines()[1:]:
            _, method, salt, hashed = line.split(":")[1].split("$")
            self.assertEqual((method, len(salt)), ("6", 16))
            expected = subprocess.run(
                ["openssl", "passwd", "-6", "-salt", salt, "s\u00e9cret"],
                capture_output=True, text=True, check=True).stdout.strip()
            self.assertEqual(expected.split("$")[3], hashed)

    def test_keep_partitions(self):
        menu = self.start_answered()
        menu.open("disks", "How to use")
        menu.type("keep", ENTER)
        shown = menu.wait("EFI boot partition")
        self.assertNotIn("tstd2", shown)
        menu.type(ENTER)
        shown = menu.wait("Partition for the system")
        self.assertNotIn("tstd1 ", shown)
        self.assertNotIn("tstd4", shown)
        menu.type("Windows", ENTER)
        shown = menu.wait("Partition for /home")
        self.assertNotIn("tstd2", shown)
        menu.type("tstd3", ENTER)
        shown = menu.wait("More disks for storage.*")
        self.assertNotIn("tstd", shown)
        menu.type(ENTER)
        menu.wait("How to combine")
        menu.type(ENTER)
        menu.wait(r"Disks +/dev/tstd2; storage: 2 disks \(mirror\)")
        # Without the partition for /home, the choice is not complete.
        menu.open("file", "File system of the system")
        menu.type("btrfs", ENTER)
        menu.wait("Where to put")
        menu.type("in the system", ENTER)
        menu.wait("Choose the partitions under Disks again")
        menu.type(ENTER)
        menu.wait("File systems +btrfs$|File systems +btrfs\n")

    def test_edit_partitions(self):
        menu = self.start()
        menu.open("disks", "How to use")
        menu.type("edit", ENTER)
        menu.wait("Disk to edit")
        menu.type("tsta", ENTER)
        menu.wait("How to use")
        self.assertTrue(os.path.exists(f"{menu.machine.root}/edited"))
        menu.type(ESCAPE)
        menu.wait(MAIN)
        menu.type(ESCAPE)
        menu.wait("Only the partition editor")

    def test_disk_disappears(self):
        menu = self.start_answered()
        menu.machine.set_devices(DISKS[1:])
        menu.open("install", "The system disk /dev/tsta is missing or in use")

    def test_disk_disappears_at_the_end(self):
        menu = self.start_answered()
        menu.open("install", "All data here")
        menu.machine.set_devices(DISKS[1:])
        menu.type("erase", ENTER)
        self.assertEqual(menu.end(), 2)

    def test_users(self):
        menu = self.start_answered()
        menu.open("users", "Choose a user")
        menu.type("bob", ENTER)
        menu.wait("Remove")
        menu.type("rights", ENTER)
        menu.wait("What bob may do")
        menu.type("admin", ENTER)
        menu.wait("bob +administrator")
        menu.type("alice", ENTER)
        menu.wait("Remove")
        menu.type("remove", ENTER)
        shown = menu.wait("Choose a user")
        self.assertNotIn("alice", shown)
        menu.type(ESCAPE)
        menu.wait("Users +bob\n")
        menu.open("install", "All data here")
        menu.type("erase", ENTER)
        self.assertEqual(menu.end(), 0)
        self.assertNotIn("alice", menu.machine.read("shadow"))
        self.assertIn('"bob") (comment . "") (admin? . #t)',
                      menu.machine.read("settings.scm"))

    def test_saved_answers(self):
        machine = self.machine(DISKS + STICK)
        menu = self.start_answered(machine)
        menu.open("answers", "Save your answers")
        menu.type("save all", ENTER)
        shown = menu.wait("USB stick:")
        self.assertNotIn("tstd1", shown)
        menu.type(ENTER)
        menu.wait("Saved your answers")
        menu.type(ENTER)
        menu.wait(MAIN)
        menu.open("install", "All data here")
        menu.type("erase", ENTER)
        self.assertEqual(menu.end(), 0)
        first = {name: machine.read(name) for name in os.listdir(machine.results)}

        other = self.start(machine)
        other.open("answers", "Save your answers")
        other.type("load", ENTER)
        other.wait("USB stick:")
        other.type(ENTER)
        other.wait("Loaded your answers")
        other.type(ENTER)
        other.wait("Host name +testhost")
        other.open("install", "All data here")
        other.type("erase", ENTER)
        self.assertEqual(other.end(), 0)
        for name, text in first.items():
            self.assertEqual(machine.read(name), text)

        machine.write("stick/praxis-answers.scm", '((host-name . "x") (oops . 1))')
        broken = self.start(machine)
        broken.open("answers", "Save your answers")
        broken.type("load", ENTER)
        broken.wait("USB stick:")
        broken.type(ENTER)
        broken.wait("the setting oops is\\s+not\\s+known")
        broken.type(ENTER)
        broken.wait("Host name +guix-desktop")

    def test_wifi(self):
        # Never let the check for the network succeed or fail by chance.
        menu = self.start()
        menu.open("network", "A network cable needs no setup")
        shown = menu.screen.text()
        self.assertRegex(shown, "Home Net +password")
        self.assertRegex(shown, "cafe +open")
        self.assertNotIn("Wired", shown)
        menu.type("home", ENTER)
        menu.wait("Password of Home Net")
        menu.type("a b\\", ENTER)
        path = f"{menu.machine.root}/var/lib/connman/installer.config"
        menu.wait("Connecting to|Could not connect|Connected")
        with open(path, encoding="utf-8") as file:
            self.assertEqual(file.read(), "[service_installer]\nType = wifi\n"
                             "SSID = 486f6d65204e6574\nPassphrase = a\\sb\\\\\n")
        self.assertEqual(os.stat(path).st_mode & 0o777, 0o600)

    def test_offline(self):
        shown = self.start(self.machine(DISKS, offline=True)).wait(MAIN)
        self.assertNotIn("Network", shown)
        self.assertNotIn("Packages", shown)

    def test_quit(self):
        menu = self.start()
        menu.type("xyz")
        menu.wait("Nothing matches")
        menu.type(ENTER, UP, DOWN, TAB, PAGE_DOWN)
        menu.type(ESCAPE)
        menu.wait("Keyboard")
        menu.type(ESCAPE)
        menu.wait("Nothing has been changed")
        menu.type(ENTER)
        menu.wait(MAIN)
        menu.type("\x03")
        menu.wait("Nothing has been changed")
        menu.type(DOWN, ENTER)
        self.assertEqual(menu.end(), 1)
        self.assertEqual(os.listdir(menu.machine.results), [])

    def test_signal(self):
        menu = self.start()
        before = termios.tcgetattr(menu.terminal)[3] & termios.ECHO
        os.kill(menu.process, signal.SIGTERM)
        self.assertEqual(menu.end(), 1)
        self.assertEqual(before, 0)

    def test_sizes(self):
        """No window is too small, and the disks to erase can always be read."""
        machine = self.machine(DISKS[:2] + [device(f"more{i}", 10) for i in range(20)])
        disks = " ".join(f'"/dev/more{i}"' for i in range(20))
        answers = change(ANSWERS, "storage-disks", f"({disks})")
        menu = self.start(machine, "--answers", machine.write("answers", answers),
                          "--credentials", machine.write("credentials", CREDENTIALS))
        for rows, columns in (24, 80), (10, 40), (3, 10), (1, 1), (60, 200):
            menu.resize(rows, columns)
            menu.type(DOWN, "a", CLEAR)
            time.sleep(0.2)
            while menu.read(0.1):
                pass
        menu.resize(24, 80)
        menu.wait(MAIN)
        menu.open("install", "Page Down show the")
        seen = set()
        for _ in range(12):
            seen |= set(re.findall(r"/dev/more\d+", menu.wait("All data|Lines")))
            menu.type(PAGE_DOWN)
            time.sleep(0.05)
        self.assertEqual(len(seen), 20)

    def test_best_match_first(self):
        menu = self.start()
        menu.open("packages", "Programs for all users")
        for query, best in (("vim", "vim"), ("gimp", "gimp"), ("emacs", "emacs"),
                            ("firefox", "firefox"), ("neovm", "neovim"),
                            ("libreof", "libreoffice")):
            menu.type(CLEAR, query)
            menu.wait(rf"> {query} .*\n\n? +\[ \] {best} ")


if __name__ == "__main__":
    unittest.main()
