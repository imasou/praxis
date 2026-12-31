/* SPDX-License-Identifier: GPL-3.0-or-later */

/* What this computer has, and the commands of the live system that deal with it. */

#include "menu.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <regex.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>


/*
 * Files and commands.
 */

/* Tests replace the root directory. */
const char *root_file(const char *path)
{
    const char *root = getenv("INSTALLER_ROOT");
    return format("%s%s", root ? root : "", path);
}

const char *data_file(const char *name)
{
    const char *directory = getenv("INSTALLER_DATA");
    return format("%s/%s", directory ? directory : "/etc/praxis-installer", name);
}

static bool succeeded(pid_t child)
{
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR)
            return false;
    return WIFEXITED(status) && !WEXITSTATUS(status);
}

/* Start COMMAND with these files as its input and output.  A negative number
   stands for /dev/null.  After SECONDS, unless 0, it is ended. */
static pid_t start(const char *const command[], int input, int output, int seconds)
{
    pid_t child = fork();
    if (child < 0)
        fail("cannot start %s: %s", command[0], strerror(errno));
    if (child)
        return child;

    int null = open("/dev/null", O_RDWR | O_CLOEXEC);
    dup2(input < 0 ? null : input, STDIN_FILENO);
    dup2(output < 0 ? null : output, STDOUT_FILENO);
    dup2(null, STDERR_FILENO);
    signal(SIGPIPE, SIG_DFL);
    alarm(seconds);                     /* goes on in the command */
    execvp(command[0], (char *const *) command);
    _exit(127);
}

/* Give INPUT, unless NULL, to COMMAND.  Return what it prints, or NULL if it
   fails. */
char *capture(const char *const command[], const char *input, int seconds)
{
    int to[2] = { -1, -1 }, from[2] = { -1, -1 };
    if ((input && pipe2(to, O_CLOEXEC)) || (!input && pipe2(from, O_CLOEXEC)))
        fail("cannot create a pipe: %s", strerror(errno));
    pid_t child = start(command, to[0], from[1], seconds);

    /* No command here both reads and prints much, so do one of them. */
    if (input) {
        close(to[0]);
        for (size_t left = strlen(input); left;) {
            ssize_t done = write(to[1], input, left);
            if (done < 0 && errno != EINTR)
                break;
            if (done > 0) {
                input += done;
                left -= done;
            }
        }
        close(to[1]);
        return succeeded(child) ? "" : NULL;
    }
    close(from[1]);
    size_t length = 0, capacity = 4096;
    char *output = allocate(capacity);
    for (;;) {
        ssize_t got = read(from[0], output + length, capacity - length - 1);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            break;
        length += got;
        if (length + 1 == capacity && !(output = realloc(output, capacity *= 2)))
            fail("out of memory");
    }
    output[length] = '\0';
    close(from[0]);
    return succeeded(child) ? output : NULL;
}

bool run(const char *const command[], int seconds)
{
    return succeeded(start(command, -1, -1, seconds));
}

/* Leave the terminal to COMMAND. */
bool run_on_terminal(const char *const command[])
{
    close_terminal();
    pid_t child = fork();
    if (!child) {
        signal(SIGPIPE, SIG_DFL);
        execvp(command[0], (char *const *) command);
        _exit(127);
    }
    bool success = child > 0 && succeeded(child);
    open_terminal();
    return success;
}


/*
 * Disks.
 */

/* Return the value of KEY in a line of `lsblk --pairs', in which unusual bytes
   look like \x20. */
static char *pair(const char *line, const char *key)
{
    const char *start = strstr(line, format(" %s=\"", key));
    if (!start)
        return "";
    start = strchr(start, '"') + 1;
    char *value = allocate(strcspn(start, "\"") + 1), *end = value;
    while (*start && *start != '"') {
        unsigned byte;
        if (sscanf(start, "\\x%2x", &byte) == 1) {
            *end++ = byte;
            start += 4;
        } else {
            *end++ = *start++;
        }
    }
    return trim(value);
}

/* List a device once for each device that it is on. */
Devices list_devices(void)
{
    const char *command[] = {
        "lsblk", "--pairs", "--bytes", "--output",
        "NAME,KNAME,PKNAME,PATH,SIZE,MODEL,TYPE,RO,FSTYPE,LABEL,PARTTYPE,PTTYPE,"
        "MOUNTPOINTS,HOTPLUG", NULL
    };
    Devices devices = { 0 };
    const char *output = capture(command, NULL, 60);
    if (!output)
        return devices;
    List lines = lines_of(output);
    devices.at = allocate(lines.count * sizeof *devices.at);
    for (int i = 0; i < lines.count; i++) {
        const char *line = lines.at[i];
        devices.at[devices.count++] = (Device) {
            .kname = pair(line, "KNAME"), .parent = pair(line, "PKNAME"),
            .path = pair(line, "PATH"), .model = pair(line, "MODEL"),
            .type = pair(line, "TYPE"), .fstype = pair(line, "FSTYPE"),
            .label = pair(line, "LABEL"), .parttype = pair(line, "PARTTYPE"),
            .pttype = pair(line, "PTTYPE"),
            .gib = strtoll(pair(line, "SIZE"), NULL, 10) >> 30,
            .read_only = same(pair(line, "RO"), "1"),
            .mounted = *pair(line, "MOUNTPOINTS"),
            .hotplug = same(pair(line, "HOTPLUG"), "1"),
        };
    }
    return devices;
}

static bool in_use(const Devices *devices, const Device *device, int depth)
{
    if (device->mounted || same(device->fstype, "iso9660") || depth > 20)
        return true;
    for (int i = 0; i < devices->count; i++)
        if (same(devices->at[i].parent, device->kname)
            && in_use(devices, &devices->at[i], depth + 1))
            return true;
    return false;
}

/* Return the disks that can be installed on, without the live medium and other
   disks in use. */
Devices disks_of(const Devices *devices)
{
    Devices disks = { allocate(devices->count * sizeof *disks.at), 0 };
    for (int i = 0; i < devices->count; i++) {
        const Device *device = &devices->at[i];
        if (same(device->type, "disk") && !device->read_only && *device->kname
            && !starts_with(device->path, "/dev/zram") && device->gib >= 1
            && !in_use(devices, device, 0))
            disks.at[disks.count++] = *device;
    }
    return disks;
}

Devices partitions_of(const Devices *devices, const Devices *disks)
{
    Devices partitions = { allocate(devices->count * sizeof *partitions.at), 0 };
    for (int i = 0; i < devices->count; i++)
        if (same(devices->at[i].type, "part") && disk_of(disks, &devices->at[i]))
            partitions.at[partitions.count++] = devices->at[i];
    return partitions;
}

/* Return the device at PATH, which can be a link such as /dev/disk/by-id/... */
const Device *find_device(const Devices *devices, const char *path)
{
    char *real = path ? realpath(path, NULL) : NULL;
    for (int i = 0; path && i < devices->count; i++)
        if (same(devices->at[i].path, real ? real : path))
            return &devices->at[i];
    return NULL;
}

const Device *disk_of(const Devices *disks, const Device *partition)
{
    for (int i = 0; partition && i < disks->count; i++)
        if (same(disks->at[i].kname, partition->parent))
            return &disks->at[i];
    return NULL;
}

bool is_esp(const Device *partition)
{
    return !strcasecmp(partition->parttype, "c12a7328-f81f-11d2-ba4b-00a0c93ec93b");
}

char *describe(const Devices *devices, const Device *device)
{
    List contents = { 0 };
    for (int i = 0; i < devices->count; i++) {
        const Device *part = &devices->at[i];
        if (!same(part->kname, device->kname) && !same(part->parent, device->kname))
            continue;
        const char *text = trim(format("%s %s", part->label, part->fstype));
        if (*text)
            append(&contents, text);
    }
    return format("%5ld GiB  %s%s(%s)", device->gib, device->model,
                  *device->model ? "  " : "",
                  contents.count ? format("has: %s", join(&contents, ", "))
                  : "empty");
}


/*
 * Graphics, keyboard and passwords.
 */

/* Return the graphics driver for this machine. */
const char *detect_graphics(void)
{
    const char *directory = root_file("/sys/bus/pci/devices"), *driver = "mesa";
    DIR *devices = opendir(directory);
    for (struct dirent *entry; devices && (entry = readdir(devices));) {
        const char *names[] = { "vendor", "class", "device" };
        long ids[3];
        for (int i = 0; i < 3; i++) {
            const char *id = read_file(format("%s/%s/%s", directory, entry->d_name,
                                              names[i]), 100);
            ids[i] = id ? strtol(id, NULL, 16) : 0;
        }
        if (ids[0] != 0x10de || ids[1] >> 16 != 0x03)
            continue;
        /* GeForce RTX 50 and newer only work with the open kernel module. */
        if (ids[2] >= 0x2b00)
            driver = "nvidia-open";
        else if (same(driver, "mesa"))
            driver = "nvidia";
    }
    if (devices)
        closedir(devices);
    return driver;
}

/* Use this layout on this console, if possible. */
void use_keyboard_layout(const char *layout, const char *variant)
{
    const char *convert[] = {
        data_file("ckbcomp"), format("-I%s", data_file("xkb")), "-rules", "base",
        layout, variant ? variant : "", NULL
    };
    const char *load[] = { "loadkeys", "--quiet", NULL };
    const char *keymap = capture(convert, NULL, 30);
    if (keymap)
        capture(load, keymap, 30);
}

/* Return a hash of PASSWORD for /etc/shadow, with a random salt. */
char *hash_password(const char *password)
{
    static const char alphabet[] =
        "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    unsigned char random[16];
    char salt[] = "$6$0123456789abcdef";
    if (getrandom(random, sizeof random, 0) != sizeof random)
        fail("cannot get random numbers");
    for (int i = 0; i < 16; i++)
        salt[3 + i] = alphabet[random[i] & 63];
    const char *hash = crypt(password, salt);
    if (!hash || !starts_with(hash, salt))
        fail("cannot hash the password");
    return format("%s", hash);
}


/*
 * Network.
 */

static bool can_resolve(void)
{
    struct addrinfo *address, hints = { .ai_socktype = SOCK_STREAM };
    return !getaddrinfo("bordeaux.guix.gnu.org", NULL, &hints, &address);
}

static pid_t start_check(void)
{
    pid_t child = fork();
    if (!child) {
        signal(SIGALRM, SIG_DFL);
        alarm(5);                       /* the resolver can take longer */
        _exit(!can_resolve());
    }
    return child;
}

/* Return what is known, without waiting: checks go on in the background. */
Network network_state(void)
{
    enum { PAUSE = 5 };                 /* seconds between checks */
    static Network state = CHECKING;
    static pid_t child;
    static time_t next;
    int status;

    if (child > 0 && waitpid(child, &status, WNOHANG) == child) {
        state = WIFEXITED(status) && !WEXITSTATUS(status) ? ONLINE : OFFLINE;
        next = time(NULL) + PAUSE;
        child = 0;
    }
    if (child <= 0 && time(NULL) >= next)
        child = start_check();
    return state;
}

bool wait_for_network(int seconds)
{
    for (time_t end = time(NULL) + seconds; time(NULL) < end; sleep(2)) {
        pid_t child = start_check();
        if (child > 0 && succeeded(child))
            return true;
    }
    return false;
}

/* Set NETWORKS to the Wi-Fi networks that ConnMan finds, and return how many
   there are. */
int list_wifi(WifiNetwork **networks)
{
    const char *enable[] = { "connmanctl", "enable", "wifi", NULL };
    const char *scan[] = { "connmanctl", "scan", "wifi", NULL };
    const char *services[] = { "connmanctl", "services", NULL };
    run(enable, 20);
    run(scan, 20);
    const char *output = capture(services, NULL, 20);
    List lines = lines_of(output ? output : "");
    regex_t pattern;
    int count = 0;

    *networks = allocate(lines.count * sizeof **networks);
    if (regcomp(&pattern, "^.{4}(.*[^ ]) +wifi_[0-9a-f]+_[0-9a-f]+_[a-z]+_([a-z0-9]+)$",
                REG_EXTENDED))
        fail("cannot compile a pattern");
    for (int i = 0; i < lines.count; i++) {
        const char *line = lines.at[i];
        regmatch_t match[3];
        if (regexec(&pattern, line, 3, match, 0))
            continue;
        (*networks)[count++] = (WifiNetwork) {
            format("%.*s", (int) (match[1].rm_eo - match[1].rm_so),
                   line + match[1].rm_so),
            format("%s", line + match[2].rm_so)
        };
    }
    regfree(&pattern);
    return count;
}

/* Escape TEXT for a GLib key file, as ConnMan and NetworkManager use. */
static void write_escaped(FILE *file, const char *text)
{
    for (; *text; text++)
        switch (*text) {
        case '\\': fputs("\\\\", file); break;
        case ' ': fputs("\\s", file); break;
        case '\t': fputs("\\t", file); break;
        case '\n': fputs("\\n", file); break;
        case '\r': fputs("\\r", file); break;
        default: fputc(*text, file);
        }
}

/* Connect to the network NAME, and return whether that works. */
bool connect_wifi(const char *name, const char *password)
{
    /* ConnMan watches this directory. */
    const char *path = root_file("/var/lib/connman/installer.config");
    unlink(path);
    int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    FILE *file = descriptor < 0 ? NULL : fdopen(descriptor, "w");
    if (!file)
        return false;
    fputs("[service_installer]\nType = wifi\nSSID = ", file);
    for (const char *s = name; *s; s++)
        fprintf(file, "%02x", (unsigned char) *s);
    if (*password) {
        fputs("\nPassphrase = ", file);
        write_escaped(file, password);
        fputc('\n', file);
    } else {
        fputs("\nSecurity = none\n", file);
    }
    return !fclose(file) && wait_for_network(30);
}

/* Write the connection for the NetworkManager of the new system. */
void write_wifi_connection(FILE *file, const char *name, const char *password)
{
    fputs("[connection]\nid=", file);
    write_escaped(file, name);
    fputs("\ntype=wifi\n\n[wifi]\nmode=infrastructure\nssid=", file);
    for (const char *s = name; *s; s++) /* a list of bytes allows any name */
        fprintf(file, "%d;", (unsigned char) *s);
    fputc('\n', file);
    if (*password) {
        fputs("\n[wifi-security]\nkey-mgmt=wpa-psk\npsk=", file);
        write_escaped(file, password);
        fputc('\n', file);
    }
    fputs("\n[ipv4]\nmethod=auto\n\n[ipv6]\nmethod=auto\n", file);
}
