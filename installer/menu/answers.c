/* SPDX-License-Identifier: GPL-3.0-or-later */

/* The answers: what they can be, their checks, and their files. */

#include "menu.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

Answers answers;
bool offline;


/*
 * Choices, from the lists that data.scm makes.
 */

static char *read_data(const char *name)
{
    char *text = read_file(data_file(name), 64 << 20);
    if (!text)
        fail("cannot read %s: %s", data_file(name), strerror(errno));
    return text;
}

/* Cut COUNT fields that end with tabs off *LINE, and return whether it has them
   all.  *LINE becomes NULL after the last field. */
static bool cut(char **line, char **fields, int count)
{
    for (int i = 0; i < count; i++)
        if (!(fields[i] = strsep(line, "\t")))
            return false;
    return true;
}

/* Return the choices of KIND: see (praxis choices). */
const Choice *choices(const char *kind, int *count)
{
    static Choice *all;
    static int all_count;
    if (!all) {
        List lines = lines_of(read_data("choices"));
        all = allocate(lines.count * sizeof *all);
        for (int i = 0; i < lines.count; i++) {
            char *fields[4];            /* kind, value, needs network?, text */
            if (!cut(&lines.at[i], fields, 4))
                fail("cannot understand %s", data_file("choices"));
            if (!offline || !same(fields[2], "network"))
                all[all_count++] = (Choice) { fields[0], fields[1], fields[3] };
        }
    }
    const Choice *first = NULL;
    *count = 0;
    for (int i = 0; i < all_count; i++)
        if (same(all[i].kind, kind)) {
            if (!first)
                first = &all[i];
            ++*count;
        }
    return first;
}

static bool is_choice(const char *kind, const char *value)
{
    int count;
    const Choice *choice = choices(kind, &count);
    for (int i = 0; i < count; i++)
        if (same(choice[i].value, value))
            return true;
    return false;
}

/* Set ITEMS to the ways to combine DISKS storage disks, the best first. */
int storage_layouts(int disks, Item *items)
{
    int count = 0;
    if (disks < 2)
        return 0;
    if (disks >= 3)
        items[count++] = (Item) { "raidz1", "one disk may fail" };
    items[count++] = (Item) { "mirror", "every disk holds a copy of everything" };
    if (disks >= 4)
        items[count++] = (Item) { "raidz2", "two disks may fail" };
    items[count++] = (Item) {
        "none", "all the space, but one failed disk loses ALL files", .warn = true
    };
    return count;
}

/* Return the country with the two-letter CODE, or "". */
const char *country(const char *code, size_t length)
{
    static List countries;
    if (!countries.count)
        countries = lines_of(read_data("iso3166.tab"));
    for (int i = 0; length == 2 && i < countries.count; i++)
        if (!strncmp(countries.at[i], code, 2) && countries.at[i][2] == '\t')
            return countries.at[i] + 3;
    return "";
}

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *) a, *(char *const *) b);
}

/* Return lines of a time zone, a tab and its place. */
const List *timezones(void)
{
    static List zones;
    if (zones.count)
        return &zones;
    List lines = lines_of(read_data("zone.tab"));
    append(&zones, "UTC\t");
    for (int i = 0; i < lines.count; i++) {
        char *rest = lines.at[i], *fields[3];
        if (*rest == '#' || !cut(&rest, fields, 3))
            continue;
        append(&zones, format("%s\t%s%s%s", fields[2],
                              country(fields[0], strlen(fields[0])),
                              rest && *rest ? ", " : "", rest ? rest : ""));
    }
    qsort(zones.at + 1, zones.count - 1, sizeof *zones.at, by_name);
    return &zones;
}

/* Return the UTF-8 locales, spelled as Guix does. */
const List *locales(void)
{
    static const char suffix[] = ".UTF-8";
    static List names;
    if (names.count)
        return &names;
    const Value *list = read_value(read_data("locales.scm"));
    for (; list && list->type == PAIR; list = list->tail) {
        const Value *entry = list->head;
        if (entry->type != PAIR || entry->head->type != STRING)
            continue;
        const char *name = entry->head->text;
        int length = strlen(name) - strlen(suffix);
        if (length > 0 && same(name + length, suffix))
            append(&names, format("%.*s.utf8", length, name));
    }
    if (!names.count)
        fail("cannot understand %s", data_file("locales.scm"));
    qsort(names.at, names.count, sizeof *names.at, by_name);
    return &names;
}

static int by_text(const void *a, const void *b)
{
    const Item *first = a, *second = b;
    return strcmp(first->text, second->text);
}

/* Return the layouts, by description.  A value is a layout, or a layout, a space
   and a variant. */
Item *keyboard_layouts(int *count)
{
    static Item *items;
    static int item_count;
    if (!items) {
        List lines = lines_of(read_data("xkb/rules/base.lst"));
        const char *section = "";
        items = allocate(lines.count * sizeof *items);
        for (int i = 0; i < lines.count; i++) {
            const char *line = lines.at[i];
            if (starts_with(line, "! ")) {
                section = trim(line + 2);
                continue;
            }
            const char *name = line + strspn(line, " ");
            int length = strcspn(name, " ");
            const char *text = name + length + strspn(name + length, " ");
            if (!length || !*text)
                continue;
            if (same(section, "layout")) {
                items[item_count++] = (Item) {
                    format("%.*s", length, name), text
                };
            } else if (same(section, "variant") && strstr(text, ": ")) {
                int layout = strcspn(text, ":");
                items[item_count++] = (Item) {
                    format("%.*s %.*s", layout, text, length, name),
                    text + layout + 2
                };
            }
        }
        qsort(items, item_count, sizeof *items, by_text);
    }
    *count = item_count;
    return items;
}

typedef struct {
    char *name, *version, *synopsis;
} Package;

/* Return all packages, by name. */
static const Package *packages(int *count)
{
    static Package *all;
    static int all_count;
    if (!all) {
        List lines = lines_of(read_data("packages"));
        all = allocate(lines.count * sizeof *all);
        for (int i = 0; i < lines.count; i++) {
            char *fields[3];
            if (cut(&lines.at[i], fields, 3))
                all[all_count++] = (Package) { fields[0], fields[1], fields[2] };
        }
    }
    *count = all_count;
    return all;
}

/* Return one item for each name of a package. */
Item *package_items(int *count)
{
    int all_count;
    const Package *all = packages(&all_count);
    Item *items = allocate(all_count * sizeof *items);
    *count = 0;
    for (int i = 0; i < all_count; i++)
        if (!i || !same(all[i].name, all[i - 1].name))
            items[(*count)++] = (Item) { all[i].name, all[i].synopsis };
    return items;
}

/* SPECIFICATION is a name, or a name, "@" and the start of a version. */
static bool is_package(const char *specification)
{
    const char *version = strrchr(specification, '@');
    size_t length = version ? (size_t) (version - specification)
        : strlen(specification);
    int count;
    const Package *all = packages(&count);
    for (int i = 0; i < count; i++) {
        if (strlen(all[i].name) != length
            || strncmp(all[i].name, specification, length))
            continue;
        if (!version)
            return true;
        size_t start = strlen(version + 1);
        if (starts_with(all[i].version, version + 1)
            && (!all[i].version[start] || all[i].version[start] == '.'))
            return true;
    }
    return false;
}


/*
 * Checks.
 */

static bool matches(const char *pattern, const char *text)
{
    regex_t expression;
    if (!text)
        return false;
    if (regcomp(&expression, pattern, REG_EXTENDED | REG_NOSUB))
        fail("cannot compile a pattern");
    bool result = !regexec(&expression, text, 0, NULL, 0);
    regfree(&expression);
    /* A range such as [a-z] could contain accented letters. */
    for (; *text; text++)
        if ((unsigned char) *text >= 0x80)
            return false;
    return result;
}

const char *host_name_complaint(const char *name)
{
    return matches("^[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?$", name)
        ? NULL : "Use up to 63 letters, digits and hyphens.";
}

static const char *const reserved_names[] = {
    "root", "nobody", "daemon", "users", "wheel", "sshd", "messagebus", "polkitd",
    "colord", "geoclue", "avahi", "pulse", "ntpd", "nscd", "tty", "video", "audio",
    "input", "disk", "kvm", "lp", "netdev", "greeter", "gdm", "sddm", "lightdm",
    "rtkit", "upower", "usbmux", "saned", "gamemode", "lpadmin", "scanner",
    "dialout", "cdrom", "floppy", "tape", "kmem", "plugdev", "cups",
    "network-manager"
};

const char *user_name_complaint(const char *name)
{
    if (!matches("^[a-z_][a-z0-9_-]{0,30}$", name))
        return "Use up to 31 lowercase letters, digits, hyphens and underscores, "
            "starting with a letter.";
    bool reserved = starts_with(name, "guix");
    for (int i = 0; i < LENGTH(reserved_names); i++)
        reserved |= same(name, reserved_names[i]);
    return reserved ? "The system uses this name itself." : NULL;
}

const char *comment_complaint(const char *comment)
{
    while (*comment) {
        int code = decode(&comment);
        if (code == ':')                /* separates the fields of /etc/passwd */
            return "Do not use colons.";
        if (code < ' ' || (code >= 0x7f && code < 0xa0))
            return "Use only printable characters.";
    }
    return NULL;
}

const char *passphrase_complaint(const char *passphrase)
{
    if (!passphrase || strlen(passphrase) < 8)
        return "Use at least 8 characters.";
    for (; *passphrase; passphrase++)   /* GRUB reads it with the US layout */
        if (*passphrase < ' ' || *passphrase > '~')
            return "Use only the characters on a US keyboard.";
    return NULL;
}

static bool is_hash(const char *hash)
{
    return matches("^\\$[A-Za-z0-9./$]+$", hash);
}

bool zfs_root(void)
{
    return same(answers.root_type, "zfs");
}

bool encrypted(void)
{
    return !same(answers.encryption, "none");
}

const char *password_of(const char *user)
{
    for (int i = 0; i < answers.password_count; i++)
        if (same(answers.passwords[i].user, user))
            return answers.passwords[i].hash;
    return NULL;
}

/* Set the password of USER, or remove it if HASH is NULL. */
void set_password(const char *user, const char *hash)
{
    int count = 0;
    Password *passwords = answers.passwords;
    for (int i = 0; i < answers.password_count; i++)
        if (!same(passwords[i].user, user))
            passwords[count++] = passwords[i];
    if (hash) {
        passwords = grow(passwords, count, sizeof *passwords);
        passwords[count++] = (Password) { format("%s", user), format("%s", hash) };
    }
    answers.passwords = passwords;
    answers.password_count = count;
}

static bool known_line(const List *lines, const char *name)
{
    size_t length = name && !strchr(name, '\t') ? strlen(name) : 0;
    for (int i = 0; length && i < lines->count; i++)
        if (starts_with(lines->at[i], name)
            && (!lines->at[i][length] || lines->at[i][length] == '\t'))
            return true;
    return false;
}

static bool known_layout(void)
{
    int count;
    const Item *items = keyboard_layouts(&count);
    const char *value = answers.variant
        ? format("%s %s", answers.layout, answers.variant) : answers.layout;
    for (int i = 0; i < count; i++)
        if (same(items[i].value, value))
            return true;
    return false;
}

static void check_partitions(List *problems, const Devices *disks,
                             const Devices *partitions)
{
    bool needs_home = !same(answers.home, "root");
    const Device *esp = find_device(partitions, answers.esp);
    const Device *root = find_device(partitions, answers.root);
    const Device *home = needs_home
        ? find_device(partitions, answers.home_partition) : NULL;

    if (!esp || !root || (needs_home && !home)) {
        append(problems, "A chosen partition is missing or in use.");
        return;
    }
    if (esp == root || esp == home || root == home) {
        append(problems, "A partition is chosen twice.");
        return;
    }
    if (!is_esp(esp))
        append(problems, "The boot partition is not an EFI partition.");
    if (root->gib < MINIMUM_ROOT)
        append(problems, format("The system partition needs at least %d GiB.",
                                MINIMUM_ROOT));
    if (!same(root->pttype, "gpt"))
        append(problems, "The disk with the system partition needs a GPT "
               "partition table.");
    for (int i = 0; i < answers.storage_disks.count; i++) {
        /* Storage disks are erased completely. */
        const Device *disk = find_device(disks, answers.storage_disks.at[i]);
        if (disk && (disk == disk_of(disks, esp) || disk == disk_of(disks, root)
                     || disk == disk_of(disks, home))) {
            append(problems, "A storage disk holds one of the chosen partitions.");
            return;
        }
    }
}

static void check_system_disk(List *problems, const Devices *disks)
{
    const Device *disk = find_device(disks, answers.system_disk);
    if (!answers.system_disk) {
        append(problems, "Choose the disk to install on.");
    } else if (!disk) {
        append(problems, format("The system disk %s is missing or in use.",
                                answers.system_disk));
    } else if (same(answers.home, "root") || zfs_root()) { /* fills the disk */
        if (disk->gib < MINIMUM_ROOT + 1)
            append(problems, format("The system disk needs at least %d GiB.",
                                    MINIMUM_ROOT + 1));
    } else if (answers.root_size < MINIMUM_ROOT) {
        append(problems, format("The system partition needs at least %d GiB.",
                                MINIMUM_ROOT));
    } else if (answers.root_size > disk->gib - 1 - MINIMUM_HOME) {
        append(problems, format("The system partition leaves less than %d GiB for "
                                "/home.", MINIMUM_HOME));
    }
}

static void check_storage(List *problems, const Devices *disks)
{
    const List *storage = &answers.storage_disks;
    const Device *system = answers.keep_partitions ? NULL
        : find_device(disks, answers.system_disk);
    Item layouts[4];
    int count = storage_layouts(storage->count, layouts);
    bool layout_known = storage->count < 2;

    for (int i = 0; i < storage->count; i++) {
        const Device *disk = find_device(disks, storage->at[i]);
        bool twice = disk && disk == system;
        for (int j = 0; j < i; j++)
            twice |= disk && disk == find_device(disks, storage->at[j]);
        if (!disk || twice) {
            append(problems, disk ? "A disk is chosen twice."
                   : "A storage disk is missing or in use.");
            break;
        }
    }
    for (int i = 0; i < count; i++)
        layout_known |= same(layouts[i].value, answers.storage_layout);
    if (!layout_known)
        append(problems, "Choose how to combine the storage disks.");
}

/* Return the reasons why the installation cannot start. */
List problems(void)
{
    static const struct {
        const char *kind;
        const char *const *answer;
        const char *problem;
    } chosen[] = {
        { "root-type", &answers.root_type,
          "The file system of the system is not known." },
        { "home", &answers.home, "The place for /home is not known." },
        { "encryption", &answers.encryption,
          "The kind of encryption is not known." },
        { "desktop", &answers.desktop, "The desktop is not known." },
        { "login-screen", &answers.login_screen, "The login screen is not known." },
        { "kernel", &answers.kernel, "The kernel is not known." },
        { "graphics", &answers.graphics, "Choose a graphics driver." },
        { "audio", &answers.audio, "The sound server is not known." },
    };
    List problems = { 0 };
    Devices devices = list_devices(), disks = disks_of(&devices);
    Devices partitions = partitions_of(&devices, &disks);
    bool nvidia = same(answers.graphics, "nvidia")
        || same(answers.graphics, "nvidia-open");

    if (answers.keep_partitions)
        check_partitions(&problems, &disks, &partitions);
    else
        check_system_disk(&problems, &disks);
    check_storage(&problems, &disks);
    if (zfs_root() && answers.keep_partitions)
        append(&problems, "ZFS for the system needs a whole disk: choose Erase "
               "under Disks.");
    if (zfs_root() && !same(answers.home, "zfs"))
        append(&problems, "With ZFS for the system, /home is on ZFS too.");
    if (zfs_root() && same(answers.encryption, "strong"))
        append(&problems, "ZFS for the system has no strong encryption: choose "
               "standard or none.");
    if (encrypted() && passphrase_complaint(answers.passphrase))
        append(&problems, "Set the disk passphrase.");
    if (host_name_complaint(answers.host_name))
        append(&problems, "The host name is not valid.");
    if (!known_line(timezones(), answers.timezone))
        append(&problems, "The time zone is not known.");
    if (!known_line(locales(), answers.locale))
        append(&problems, "The language is not known.");
    if (!known_layout())
        append(&problems, "The keyboard layout is not known.");
    for (int i = 0; i < LENGTH(chosen); i++)
        if (!is_choice(chosen[i].kind, *chosen[i].answer))
            append(&problems, chosen[i].problem);
    if (nvidia && same(answers.desktop, "sway"))
        append(&problems, "Sway does not work with the NVIDIA driver: choose "
               "another desktop, or mesa.");
    if (nvidia && same(answers.kernel, "linux-libre-lts"))
        append(&problems, "The NVIDIA driver does not work with linux-libre-lts: "
               "choose another kernel, or mesa.");
    if (same(answers.desktop, "none")
        && (same(answers.login_screen, "gdm") || same(answers.login_screen, "sddm")
            || same(answers.login_screen, "lightdm")))
        append(&problems, "This login screen needs a desktop: choose one, or "
               "tuigreet or none.");
    for (int i = 0; i < answers.features.count; i++)
        if (!is_choice("feature", answers.features.at[i]))
            append(&problems, format("The feature %s is not known.",
                                     answers.features.at[i]));
    for (int i = 0; i < answers.packages.count; i++)
        if (!is_package(answers.packages.at[i]))
            append(&problems, format("The package %s is not known.",
                                     answers.packages.at[i]));

    bool administrator = is_hash(answers.root_password);
    if (answers.root_password && !administrator)
        append(&problems, "The root password is not valid.");
    for (int i = 0; i < answers.user_count; i++) {
        const User *user = &answers.users[i];
        administrator |= user->admin;
        if (user_name_complaint(user->name) || comment_complaint(user->comment))
            append(&problems, "A user name is not valid.");
        else if (!is_hash(password_of(user->name)))
            append(&problems, format("The user %s has no password.", user->name));
        for (int j = 0; j < i; j++)
            if (same(user->name, answers.users[j].name))
                append(&problems, "Two users have the same name.");
    }
    if (!administrator)
        append(&problems, "Add a user who is an administrator, or set a root "
               "password.");
    return problems;
}


/*
 * Files.
 */

void set_defaults(void)
{
    static const char *const features[] = {
        "firewall", "zram", "fonts", "cleanup", "gaming"
    };
    answers = (Answers) {
        .host_name = "guix-desktop", .timezone = "UTC", .locale = "en_US.utf8",
        .layout = "us", .desktop = "glasses", .login_screen = "lightdm",
        .kernel = "linux-lts", .graphics = detect_graphics(), .audio = "pipewire",
        .root_size = 150, .root_type = "ext4", .home = "zfs",
        .encryption = "standard",
    };
    for (int i = 0; i < LENGTH(features); i++)
        if (is_choice("feature", features[i])) /* the offline ISO lacks some */
            append(&answers.features, features[i]);
}

static bool is_string(const Value *value)
{
    return value->type == STRING;
}

static bool is_false(const Value *value)
{
    return value->type == BOOLEAN && !value->number;
}

static bool read_strings(const Value *value, List *list)
{
    *list = (List) { 0 };
    for (; value->type == PAIR && is_string(value->head); value = value->tail)
        append(list, value->head->text);
    return value->type == NIL;
}

static const Value *lookup(const Value *alist, const char *key)
{
    for (; alist->type == PAIR; alist = alist->tail)
        if (alist->head->type == PAIR && alist->head->head->type == SYMBOL
            && same(alist->head->head->text, key))
            return alist->head->tail;
    return NULL;
}

static bool read_users(const Value *value, Answers *into)
{
    into->users = NULL;
    into->user_count = 0;
    for (; value->type == PAIR; value = value->tail) {
        const Value *name = lookup(value->head, "name");
        const Value *comment = lookup(value->head, "comment");
        const Value *admin = lookup(value->head, "admin?");
        if (!name || !is_string(name) || !comment || !is_string(comment)
            || !admin || admin->type != BOOLEAN)
            return false;
        into->users = grow(into->users, into->user_count, sizeof *into->users);
        into->users[into->user_count++] = (User) {
            name->text, comment->text, admin->number
        };
    }
    return value->type == NIL;
}

static bool read_partitions(const Value *value, Answers *into)
{
    into->keep_partitions = !is_false(value);
    if (!into->keep_partitions)
        return true;
    const Value *esp = lookup(value, "esp"), *root = lookup(value, "root"),
        *home = lookup(value, "home");
    if (!esp || !is_string(esp) || !root || !is_string(root)
        || (home && !is_string(home) && !is_false(home)))
        return false;
    into->esp = esp->text;
    into->root = root->text;
    into->home_partition = home ? home->text : NULL;
    return true;
}

static bool read_passwords(const Value *value, Answers *into)
{
    into->passwords = NULL;
    into->password_count = 0;
    for (; value->type == PAIR; value = value->tail) {
        const Value *entry = value->head;
        if (entry->type != PAIR || !is_string(entry->head) || !is_string(entry->tail))
            return false;
        into->passwords = grow(into->passwords, into->password_count,
                               sizeof *into->passwords);
        into->passwords[into->password_count++] = (Password) {
            entry->head->text, entry->tail->text
        };
    }
    return value->type == NIL;
}

/* A setting that is a string, or, if OPTIONAL, #f. */
typedef struct {
    const char *key;
    const char **answer;
    bool optional;
} Setting;

/* Return whether VALUE fits KEY, and put it into INTO. */
static bool read_setting(const char *key, const Value *value, bool secret,
                         Answers *into, bool *known)
{
    const Setting public_settings[] = {
        { "host-name", &into->host_name }, { "timezone", &into->timezone },
        { "locale", &into->locale }, { "desktop", &into->desktop },
        { "login-screen", &into->login_screen }, { "kernel", &into->kernel },
        { "graphics", &into->graphics, true }, { "audio", &into->audio },
        { "system-disk", &into->system_disk, true },
        { "root-type", &into->root_type }, { "home", &into->home },
        { "encryption", &into->encryption },
        { "storage-layout", &into->storage_layout, true },
    };
    const Setting secret_settings[] = {
        { "disk-passphrase", &into->passphrase, true },
        { "root-password", &into->root_password, true },
    };
    const Setting *settings = secret ? secret_settings : public_settings;
    int count = secret ? LENGTH(secret_settings) : LENGTH(public_settings);
    List strings;

    *known = true;
    for (int i = 0; i < count; i++)
        if (same(key, settings[i].key)) {
            *settings[i].answer = value->text;
            return is_string(value) || (settings[i].optional && is_false(value));
        }
    if (secret) {
        if (same(key, "user-passwords"))
            return read_passwords(value, into);
        if (same(key, "wifi")) {
            bool pair = value->type == PAIR && is_string(value->head)
                && is_string(value->tail);
            into->wifi_name = pair ? value->head->text : NULL;
            into->wifi_password = pair ? value->tail->text : NULL;
            return pair || is_false(value);
        }
    } else if (same(key, "keyboard-layout")) {
        if (!read_strings(value, &strings) || strings.count < 1 || strings.count > 2)
            return false;
        into->layout = strings.at[0];
        into->variant = strings.count > 1 ? strings.at[1] : NULL;
        return true;
    } else if (same(key, "root-size")) {
        into->root_size = value->number;
        return value->type == NUMBER;
    } else if (same(key, "features")) {
        return read_strings(value, &into->features);
    } else if (same(key, "packages")) {
        return read_strings(value, &into->packages);
    } else if (same(key, "storage-disks")) {
        return read_strings(value, &into->storage_disks);
    } else if (same(key, "users")) {
        return read_users(value, into);
    } else if (same(key, "partitions")) {
        return read_partitions(value, into);
    }
    *known = false;
    return false;
}

/* Replace the answers that are in the file PATH, if all of it is valid. */
static char *load(const char *path, bool secret)
{
    const char *text = read_file(path, 1 << 20);
    if (!text)
        return format("Cannot read %s: %s.", path, strerror(errno));
    const Value *list = read_value(text);
    Answers loaded = answers;
    for (; list && list->type == PAIR; list = list->tail) {
        const Value *entry = list->head;
        bool known;
        if (entry->type != PAIR || entry->head->type != SYMBOL)
            break;
        if (!read_setting(entry->head->text, entry->tail, secret, &loaded, &known))
            return format(known ? "%s: the value of %s is not valid."
                          : "%s: the setting %s is not known.", path,
                          entry->head->text);
    }
    if (!list || list->type != NIL)
        return format("%s is not a file of answers.", path);
    if (!loaded.graphics)
        loaded.graphics = detect_graphics();
    answers = loaded;
    return NULL;
}

char *load_answers(const char *path)
{
    return load(path, false);
}

char *load_credentials(const char *path)
{
    return load(path, true);
}

static FILE *create(const char *path, int mode)
{
    unlink(path);
    int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    return descriptor < 0 ? NULL : fdopen(descriptor, "w");
}

/* Close FILE, or explain why it or an earlier write failed. */
static char *finish(FILE *file, const char *path)
{
    bool success = file && !fflush(file) && !ferror(file)
        && !fsync(fileno(file));
    int error = errno;
    if (file)
        fclose(file);
    return success ? NULL : format("Cannot write %s: %s.", path, strerror(error));
}

static void write_setting(FILE *file, const char *key, const char *value)
{
    fprintf(file, "\n (%s . ", key);
    if (value)
        write_string(file, value);
    else
        fputs("#f", file);
    fputc(')', file);
}

static void write_list(FILE *file, const char *key, const List *list)
{
    fprintf(file, "\n (%s", key);
    for (int i = 0; i < list->count; i++) {
        fputc(' ', file);
        write_string(file, list->at[i]);
    }
    fputc(')', file);
}

/* Write the settings of the new system, without the closing parenthesis. */
static void write_settings(FILE *file)
{
    char *layout[] = { (char *) answers.layout, (char *) answers.variant };
    const List keyboard = { layout, answers.variant ? 2 : 1 };

    /* No line break yet: install.sh indents these lines for /etc/config.scm. */
    fputs("((host-name . ", file);
    write_string(file, answers.host_name);
    fputc(')', file);
    write_setting(file, "timezone", answers.timezone);
    write_setting(file, "locale", answers.locale);
    write_list(file, "keyboard-layout", &keyboard);
    write_setting(file, "desktop", answers.desktop);
    write_setting(file, "login-screen", answers.login_screen);
    write_setting(file, "kernel", answers.kernel);
    write_setting(file, "graphics", answers.graphics);
    write_setting(file, "audio", answers.audio);
    write_list(file, "features", &answers.features);
    write_list(file, "packages", &answers.packages);
    fputs("\n (users", file);
    for (int i = 0; i < answers.user_count; i++) {
        fputs(i ? "\n        ((name . " : " ((name . ", file);
        write_string(file, answers.users[i].name);
        fputs(") (comment . ", file);
        write_string(file, answers.users[i].comment);
        fprintf(file, ") (admin? . #%c))", answers.users[i].admin ? 't' : 'f');
    }
    fputc(')', file);
}

char *save_answers(const char *path)
{
    FILE *file = create(path, 0644);
    if (!file)
        return finish(file, path);
    fputs(";; Answers of the Praxis installer.\n", file);
    write_settings(file);
    write_setting(file, "system-disk", answers.system_disk);
    fprintf(file, "\n (root-size . %ld)", answers.root_size);
    if (answers.keep_partitions) {
        fputs("\n (partitions (esp . ", file);
        write_string(file, answers.esp);
        fputs(") (root . ", file);
        write_string(file, answers.root);
        fputs(") (home . ", file);
        if (answers.home_partition)
            write_string(file, answers.home_partition);
        else
            fputs("#f", file);
        fputs("))", file);
    } else {
        write_setting(file, "partitions", NULL);
    }
    write_setting(file, "root-type", answers.root_type);
    write_setting(file, "home", answers.home);
    write_setting(file, "encryption", answers.encryption);
    write_list(file, "storage-disks", &answers.storage_disks);
    write_setting(file, "storage-layout", answers.storage_layout);
    fputs(")\n", file);
    return finish(file, path);
}

char *save_credentials(const char *path)
{
    FILE *file = create(path, 0600);
    if (!file)
        return finish(file, path);
    fputs(";; Passwords for the Praxis installer.  The disk passphrase and the "
          "Wi-Fi password are\n;; readable: keep this file secret.\n(", file);
    write_setting(file, "disk-passphrase", answers.passphrase);
    write_setting(file, "root-password", answers.root_password);
    fputs("\n (user-passwords", file);
    for (int i = 0; i < answers.password_count; i++) {
        fputs(" (", file);
        write_string(file, answers.passwords[i].user);
        fputs(" . ", file);
        write_string(file, answers.passwords[i].hash);
        fputc(')', file);
    }
    fputc(')', file);
    if (answers.wifi_name) {
        fputs("\n (wifi ", file);
        write_string(file, answers.wifi_name);
        fputs(" . ", file);
        write_string(file, answers.wifi_password);
        fputc(')', file);
    } else {
        write_setting(file, "wifi", NULL);
    }
    fputs(")\n", file);
    return finish(file, path);
}

static void write_plan(FILE *file)
{
    Devices devices = list_devices(), disks = disks_of(&devices);
    Devices partitions = partitions_of(&devices, &disks);
    const char *paths[4] = { "", "", "", "" };
    const char *const chosen[] = {
        answers.keep_partitions ? NULL : answers.system_disk,
        answers.keep_partitions ? answers.esp : NULL,
        answers.keep_partitions ? answers.root : NULL,
        answers.keep_partitions && same(answers.home, "zfs")
            ? answers.home_partition : NULL,
    };
    /* Only names that lsblk gave: install.sh runs this file. */
    for (int i = 0; i < 4; i++) {
        const Device *device = find_device(i ? &partitions : &disks, chosen[i]);
        if (chosen[i] && !device)
            fail("%s is missing or in use", chosen[i]);
        if (device)
            paths[i] = device->path;
    }
    fprintf(file, "SYSTEM_DISK=%s\nROOT_GIB=%ld\nESP=%s\nROOT=%s\n"
            "HOME_PARTITION=%s\nROOT_TYPE=%s\nHOME_ON=%s\nENCRYPT=%s\n",
            paths[0], answers.root_size, paths[1], paths[2], paths[3],
            answers.root_type, answers.home,
            encrypted() ? answers.encryption : "");
    fputs("STORAGE_DISKS=(", file);
    for (int i = 0; i < answers.storage_disks.count; i++) {
        const Device *disk = find_device(&disks, answers.storage_disks.at[i]);
        if (!disk)
            fail("%s is missing or in use", answers.storage_disks.at[i]);
        fprintf(file, "%s%s", i ? " " : "", disk->path);
    }
    fprintf(file, ")\nSTORAGE_LAYOUT=%s\n", answers.storage_disks.count > 1
            ? answers.storage_layout : "none");
}

static void write_shadow(FILE *file)
{
    long today = time(NULL) / 86400;
    /* "!" allows no password. */
    fprintf(file, "root:%s:%ld::::::\n",
            answers.root_password ? answers.root_password : "!", today);
    for (int i = 0; i < answers.user_count; i++)
        fprintf(file, "%s:%s:%ld::::::\n", answers.users[i].name,
                password_of(answers.users[i].name), today);
}

static void write_part_of_configuration(FILE *file)
{
    fputs(";; Settings for /etc/config.scm.\n", file);
    write_settings(file);
    fputs(")\n", file);
}

static void write_passphrase(FILE *file)
{
    if (encrypted())
        fputs(answers.passphrase, file);
}

static void write_wifi(FILE *file)
{
    write_wifi_connection(file, answers.wifi_name, answers.wifi_password);
}

/* Write everything that install.sh needs to DIRECTORY. */
char *write_results(const char *directory)
{
    const struct {
        const char *name;
        int mode;
        void (*write)(FILE *);
    } files[] = {
        { "settings.scm", 0644, write_part_of_configuration },
        { "plan.sh", 0600, write_plan }, { "passphrase", 0400, write_passphrase },
        { "shadow", 0600, write_shadow },
        { "wifi.nmconnection", 0600, write_wifi },
    };
    for (int i = 0; i < LENGTH(files) - !answers.wifi_name; i++) {
        const char *path = format("%s/%s", directory, files[i].name);
        FILE *file = create(path, files[i].mode);
        if (file)
            files[i].write(file);
        char *problem = finish(file, path);
        if (problem)
            return problem;
    }
    return NULL;
}
