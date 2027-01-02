/* SPDX-License-Identifier: GPL-3.0-or-later */

/* The main menu and what is behind each of its entries. */

#include "menu.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool partitions_edited;


/*
 * Common questions.
 */

static int position_of(const Item *items, int count, const char *value)
{
    for (int i = 0; i < count; i++)
        if (same(items[i].value, value))
            return i;
    return 0;
}

/* Let the user choose one of ITEMS, starting at the one with the value CURRENT.
   Return its value, or NULL. */
static const char *choose_value(const char *title, const char *text,
                                const Item *items, int count, const char *current)
{
    int index = choose(title, text, items, count,
                       position_of(items, count, current));
    return index < 0 ? NULL : items[index].value;
}

static Item *choice_items(const char *kind, int *count)
{
    const Choice *choice = choices(kind, count);
    Item *items = allocate(*count * sizeof *items);
    for (int i = 0; i < *count; i++)
        items[i] = (Item) { choice[i].value, choice[i].text };
    return items;
}

/* Ask for the answer *ANSWER, one of the choices of KIND. */
static bool choose_answer(const char *title, const char *text, const char *kind,
                          const char **answer)
{
    int count;
    const Item *items = choice_items(kind, &count);
    const char *value = choose_value(title, text, items, count, *answer);
    if (value)
        *answer = value;
    return value;
}

static const char *first_password;

static const char *empty_complaint(const char *password)
{
    return *password ? NULL : "The password is empty.";
}

static const char *repeated_complaint(const char *password)
{
    return same(password, first_password) ? NULL
        : "This differs from the first time.  Try again, or go back with Esc.";
}

/* Ask for a password twice.  Going back from the second time asks for the first
   again. */
static char *ask_password(const char *title, const char *text,
                          const char *(*complaint)(const char *))
{
    while ((first_password = ask_hidden(title, text, complaint))) {
        char *password = ask_hidden(title, "The same again, to be sure:",
                                    repeated_complaint);
        if (password)
            return password;
    }
    return NULL;
}


/*
 * Network.
 */

static const char *network_text(void)
{
    if (answers.wifi_name)
        return answers.wifi_name;
    switch (network_state()) {
    case ONLINE: return "connected";
    case OFFLINE: return "offline";
    default: return "checking...";
    }
}

static void configure_network(void)
{
    static const char other[] = "Other", none[] = "None", title[] = "Network";
    WifiNetwork *networks;

    busy(title, "Looking for Wi-Fi networks...");
    int count = list_wifi(&networks);
    Item *items = allocate((count + 2) * sizeof *items);
    for (int i = 0; i < count; i++)
        items[i] = (Item) {
            networks[i].name, same(networks[i].security, "none") ? "open" : "password"
        };
    items[count] = (Item) { other, "type the name of a hidden network",
                            .gap = count > 0 };
    items[count + 1] = (Item) { none, "do not use Wi-Fi" };

    int index = choose(title, format(
        "This computer is %s.\n\nA network cable needs no setup.  To use Wi-Fi, "
        "choose a network.  The new system will connect to it as well.",
        network_state() == ONLINE ? "online" : "offline"), items, count + 2, 0);
    if (index < 0)
        return;
    if (index == count + 1) {
        answers.wifi_name = answers.wifi_password = NULL;
        return;
    }
    const char *name = index < count ? networks[index].name
        : ask(title, "Name of the network:", "", NULL);
    if (!name || !*name)
        return;
    const char *password = "";
    if (index == count || !same(networks[index].security, "none"))
        password = ask_hidden(title, format("Password of %s%s:", name,
                                            index == count
                                            ? ", or nothing if it has none" : ""),
                              NULL);
    if (!password)
        return;

    busy(title, format("Connecting to %s...", name));
    if (connect_wifi(name, password)) {
        answers.wifi_name = name;
        answers.wifi_password = password;
        tell(title, format("Connected to %s.", name));
    } else {
        tell(title, format("Could not connect to %s.  Check the password and try "
                           "again.", name));
    }
}


/*
 * Disks.
 */

static const char disks_title[] = "Disks";

static Item *device_items(const Devices *all, const Devices *devices)
{
    Item *items = allocate(devices->count * sizeof *items);
    for (int i = 0; i < devices->count; i++)
        items[i] = (Item) { devices->at[i].path, describe(all, &devices->at[i]) };
    return items;
}

/* Ask for the storage disks among DISKS, except those in USED, and how to combine
   them.  Return false if the user goes back. */
static bool choose_storage(const Devices *all, const Devices *disks,
                           const Device *const used[], int used_count)
{
    Devices free = { allocate(disks->count * sizeof *free.at), 0 };
    List storage = { 0 };
    const char *layout = NULL;

    for (int i = 0; i < disks->count; i++) {
        bool is_used = false;
        for (int j = 0; j < used_count; j++)
            is_used |= used[j] == &disks->at[i];
        if (!is_used)
            free.at[free.count++] = disks->at[i];
    }
    if (free.count) {
        Item *items = device_items(all, &free);
        for (int i = 0; i < answers.storage_disks.count; i++) {
            const Device *disk = find_device(&free, answers.storage_disks.at[i]);
            if (disk)
                items[disk - free.at].on = true;
        }
        if (!choose_several(disks_title, "More disks for storage, as /storage.  "
                            WARN "Those you select will be erased too." WARN
                            "  Select none to leave them alone.",
                            items, free.count))
            return false;
        for (int i = 0; i < free.count; i++)
            if (items[i].on)
                append(&storage, items[i].value);
    }
    Item layouts[4];
    int count = storage_layouts(storage.count, layouts);
    if (count && !(layout = choose_value(disks_title,
                                         "How to combine the storage disks:",
                                         layouts, count, answers.storage_layout)))
        return false;
    answers.storage_disks = storage;
    answers.storage_layout = layout;
    return true;
}

static long largest_root;

static const char *root_size_complaint(const char *text)
{
    char *end;
    long size = strtol(text, &end, 10);
    return *text >= '0' && *text <= '9' && !*end && size >= MINIMUM_ROOT
        && size <= largest_root ? NULL
        : format("Enter a whole number from %d to %ld.", MINIMUM_ROOT, largest_root);
}

static void erase_disk(void)
{
    Devices all = list_devices(), disks = disks_of(&all);
    Item *items = device_items(&all, &disks);
    bool zfs_home = same(answers.home, "zfs") && !zfs_root();
    long needed = MINIMUM_ROOT + 1 + (zfs_home ? MINIMUM_HOME : 0);
    long size = answers.root_size;
    const Device *current = find_device(&disks, answers.system_disk);

    int index = choose(disks_title, "Disk for the system and /home.  " WARN
                       "Everything on it will be erased" WARN
                       ", but only after you confirm at the end.",
                       items, disks.count, current ? current - disks.at : 0);
    if (index < 0)
        return;
    const Device *disk = &disks.at[index];
    if (disk->gib < needed) {
        tell(disks_title, format("%s is too small: the system needs %ld GiB.",
                                 disk->path, needed));
        return;
    }
    if (zfs_home) {
        largest_root = disk->gib - 1 - MINIMUM_HOME;
        const char *text = ask(disks_title, format(
            "Size of the system partition in GiB, from %d to %ld.  The rest of %s "
            "is for /home.", MINIMUM_ROOT, largest_root, disk->path),
            format("%ld", size < largest_root ? size : largest_root),
            root_size_complaint);
        if (!text)
            return;
        size = strtol(text, NULL, 10);
    }
    if (choose_storage(&all, &disks, &disk, 1)) {
        answers.system_disk = disk->path;
        answers.keep_partitions = false;
        answers.root_size = size;
    }
}

/* Ask for one of PARTITIONS that is at least GIB large and not in USED.  It has
   to be an EFI partition if ESP, and must not be one otherwise. */
static const Device *choose_partition(const char *text, const Devices *all,
                                      const Devices *partitions, bool esp, long gib,
                                      const Device *used, const char *current)
{
    Devices candidates = { allocate(partitions->count * sizeof *candidates.at), 0 };
    for (int i = 0; i < partitions->count; i++) {
        const Device *partition = &partitions->at[i];
        if (is_esp(partition) == esp && partition->gib >= gib && partition != used)
            candidates.at[candidates.count++] = *partition;
    }
    if (!candidates.count) {
        tell(disks_title, format("%s\n\nThere is none.  Create one first: choose "
                                 "Edit under Disks.", text));
        return NULL;
    }
    const char *path = choose_value(disks_title, text, device_items(all, &candidates),
                                    candidates.count, current);
    return path ? find_device(partitions, path) : NULL;
}

static void keep_partitions(void)
{
    Devices all = list_devices(), disks = disks_of(&all);
    Devices partitions = partitions_of(&all, &disks);
    const Device *home = NULL;

    const Device *esp = choose_partition(
        "EFI boot partition.  Its files are kept, so other systems still start.",
        &all, &partitions, true, 0, NULL, answers.esp);
    if (!esp)
        return;
    const Device *root = choose_partition(
        format("Partition for the system, at least %d GiB.  " WARN
               "It will be erased." WARN, MINIMUM_ROOT),
        &all, &partitions, false, MINIMUM_ROOT, NULL, answers.root);
    if (!root)
        return;
    if (!same(answers.home, "root")
        && !(home = choose_partition("Partition for /home, on ZFS.  " WARN
                                     "It will be erased." WARN, &all, &partitions,
                                     false, 0, root, answers.home_partition)))
        return;

    const Device *used[] = {
        disk_of(&disks, esp), disk_of(&disks, root), disk_of(&disks, home)
    };
    if (choose_storage(&all, &disks, used, LENGTH(used))) {
        answers.system_disk = NULL;
        answers.keep_partitions = true;
        answers.esp = esp->path;
        answers.root = root->path;
        answers.home_partition = home ? home->path : NULL;
    }
}

static void edit_partitions(void)
{
    Devices all = list_devices(), disks = disks_of(&all);
    int index = choose(disks_title, "Disk to edit.  " WARN "The editor changes the "
                       "disk as soon as you choose Write in it." WARN "  To make "
                       "room, first shrink the other system's partition from that "
                       "system.", device_items(&all, &disks), disks.count, 0);
    if (index < 0)
        return;
    const char *edit[] = { "cfdisk", disks.at[index].path, NULL };
    const char *settle[] = { "udevadm", "settle", NULL };
    partitions_edited = true;
    if (!run_on_terminal(edit))
        tell(disks_title, "The partition editor stopped with an error.");
    run(settle, 30);
}

static void configure_disks(void)
{
    static const Item items[] = {
        { "Erase", "use a whole disk" },
        { "Keep", "use existing partitions, next to other systems" },
        { "Edit", "create or delete partitions with cfdisk" },
    };
    for (;;) {
        Devices all = list_devices();
        if (!disks_of(&all).count) {
            tell(disks_title, "Found no disk that is free to use.");
            return;
        }
        switch (choose(disks_title, "How to use the disks:", items, LENGTH(items),
                       answers.keep_partitions)) {
        case 0: erase_disk(); return;
        case 1: keep_partitions(); return;
        case 2: edit_partitions(); break;
        default: return;
        }
    }
}

static const char *disks_text(void)
{
    const char *disk = answers.keep_partitions ? answers.root : answers.system_disk;
    const List *storage = &answers.storage_disks;
    if (!disk)
        return "not chosen";
    return format("%s%s%s", disk,
                  answers.keep_partitions || same(answers.home, "root")
                  || zfs_root() ? ""
                  : format(", %ld GiB for the system", answers.root_size),
                  !storage->count ? ""
                  : storage->count == 1 ? format("; storage: %s", storage->at[0])
                  : format("; storage: %d disks (%s)", storage->count,
                           answers.storage_layout ? answers.storage_layout : "?"));
}

static void configure_file_systems(void)
{
    static const char title[] = "File systems";
    const char *type = answers.root_type, *home = answers.home;
    if (!choose_answer(title, "File system of the system:", "root-type", &type))
        return;
    if (same(type, "zfs"))
        home = "zfs";
    else if (!choose_answer(title, "Where to put /home:", "home", &home))
        return;
    answers.root_type = type;
    if (same(home, answers.home))
        return;
    answers.home = home;
    /* The choice of partitions depends on this. */
    if (answers.keep_partitions) {
        answers.keep_partitions = false;
        tell(title, "Choose the partitions under Disks again.");
    }
}

static void configure_encryption(void)
{
    static const char title[] = "Encryption";
    const char *kind = answers.encryption;
    if (!choose_answer(title, "How to encrypt the disks:", "encryption", &kind))
        return;
    if (same(kind, "none")) {
        answers.encryption = kind;
        answers.passphrase = NULL;
        return;
    }
    if (same(kind, "strong"))
        tell(title, "Every guess of the passphrase takes 512 MiB of memory, here and "
             "at every start, which then takes longer.  Use a long passphrase, such "
             "as six random words: it matters more than anything else.\n\n"
             "ZFS pools get a random key, which is on the encrypted system disk.  "
             WARN "Without that disk, their files are lost" WARN ": after the "
             "installation, copy /etc/zfs/key to a safe place.");

    /* GRUB always uses the US layout, so use it here too: the same keys then give
       the same passphrase. */
    use_keyboard_layout("us", NULL);
    const char *passphrase = ask_password(
        title, "This passphrase unlocks the disks at every start.  It is read with "
        "the US keyboard layout, here and at every start, whatever layout you "
        "choose.\n\nAt least 8 letters, digits or symbols:", passphrase_complaint);
    use_keyboard_layout(answers.layout, answers.variant);
    if (passphrase) {
        answers.encryption = kind;
        answers.passphrase = passphrase;
    }
}


/*
 * Users.
 */

static const char users_title[] = "Users";

static const char *new_user_complaint(const char *name)
{
    for (int i = 0; i < answers.user_count; i++)
        if (same(answers.users[i].name, name))
            return "This user exists already.";
    return user_name_complaint(name);
}

static bool ask_user_password(const char *name)
{
    const char *password = ask_password(users_title, format("Password for %s:", name),
                                        empty_complaint);
    if (password)
        set_password(name, hash_password(password));
    return password;
}

static int ask_admin(const char *name, bool admin)
{
    static const Item items[] = {
        { "Administrator", "can change the system, with sudo" },
        { "Normal user", "cannot" },
    };
    return choose(users_title, format("What %s may do:", name), items, 2, !admin);
}

static void add_user(void)
{
    char *name = ask(users_title, "User name:", "", new_user_complaint);
    if (!name)
        return;
    char *comment = ask(users_title, format("Full name of %s (optional):", name), "",
                        comment_complaint);
    if (!comment)
        return;
    int kind = ask_admin(name, true);
    if (kind < 0 || !ask_user_password(name))
        return;
    answers.users = grow(answers.users, answers.user_count, sizeof *answers.users);
    answers.users[answers.user_count++] = (User) { name, comment, kind == 0 };
}

static void edit_user(User *user)
{
    const Item items[] = {
        { "Password", "change the password" },
        { "Rights", user->admin ? "administrator" : "normal user" },
        { "Remove", "remove this user" },
    };
    int kind;
    switch (choose(users_title, user->name, items, LENGTH(items), 0)) {
    case 0:
        ask_user_password(user->name);
        break;
    case 1:
        if ((kind = ask_admin(user->name, user->admin)) >= 0)
            user->admin = kind == 0;
        break;
    case 2:
        set_password(user->name, NULL);
        memmove(user, user + 1,
                (answers.users + --answers.user_count - user) * sizeof *user);
    }
}

static void configure_users(void)
{
    if (!answers.user_count)
        add_user();
    while (answers.user_count) {
        int count = answers.user_count;
        Item *items = allocate((count + 1) * sizeof *items);
        for (int i = 0; i < count; i++) {
            bool ready = password_of(answers.users[i].name);
            items[i] = (Item) {
                answers.users[i].name,
                format("%s%s", answers.users[i].admin ? "administrator"
                       : "normal user", ready ? "" : ", no password"),
                .warn = !ready
            };
        }
        items[count] = (Item) { "Add", "add a user", .gap = true };
        int index = choose(users_title, "Choose a user to change, or add one.",
                           items, count + 1, count);
        if (index < 0)
            return;
        if (index == count)
            add_user();
        else
            edit_user(&answers.users[index]);
    }
}

static const char *users_text(void)
{
    List names = { 0 };
    for (int i = 0; i < answers.user_count; i++)
        append(&names, answers.users[i].name);
    return names.count ? join(&names, ", ") : NULL;
}

static void configure_root_password(void)
{
    static const char title[] = "Root password";
    static const Item items[] = {
        { "Disable", "nobody can log in as root" },
        { "Set", "choose a root password" },
    };
    const char *password;
    switch (choose(title, "Administrators can use sudo, so root needs no password.",
                   items, LENGTH(items), answers.root_password != NULL)) {
    case 0:
        answers.root_password = NULL;
        break;
    case 1:
        if ((password = ask_password(title, "Password for root:", empty_complaint)))
            answers.root_password = hash_password(password);
    }
}


/*
 * The rest of the system.
 */

static void configure_host_name(void)
{
    const char *name = ask("Host name", "Name of this computer on the network:",
                           answers.host_name, host_name_complaint);
    if (name)
        answers.host_name = name;
}

static void configure_timezone(void)
{
    const List *zones = timezones();
    Item *items = allocate(zones->count * sizeof *items);
    for (int i = 0; i < zones->count; i++) {
        int length = strcspn(zones->at[i], "\t");
        items[i] = (Item) { format("%.*s", length, zones->at[i]),
                            zones->at[i] + length + 1 };
    }
    const char *zone = choose_value("Time zone", "Type a city or a country.", items,
                                    zones->count, answers.timezone);
    if (zone)
        answers.timezone = zone;
}

static void configure_locale(void)
{
    const List *names = locales();
    Item *items = allocate(names->count * sizeof *items);
    for (int i = 0; i < names->count; i++) {
        const char *code = strchr(names->at[i], '_');
        items[i] = (Item) {
            names->at[i], code ? country(code + 1, strcspn(code + 1, ".@")) : ""
        };
    }
    const char *name = choose_value(
        "Language", "Language and country of the new system.  For example, de_CH is "
        "German in Switzerland.", items, names->count, answers.locale);
    if (name)
        answers.locale = name;
}

static const char *keyboard_text(void)
{
    return answers.variant ? format("%s %s", answers.layout, answers.variant)
        : answers.layout;
}

static void configure_keyboard(void)
{
    int count;
    const Item *items = keyboard_layouts(&count);
    const char *value = choose_value("Keyboard", "Type the name or the code of a "
                                     "layout.", items, count, keyboard_text());
    if (!value)
        return;
    int length = strcspn(value, " ");
    answers.layout = format("%.*s", length, value);
    answers.variant = value[length] ? value + length + 1 : NULL;
    busy("Keyboard", "Changing the layout...");
    use_keyboard_layout(answers.layout, answers.variant);
}

static void configure_desktop(void)
{
    const char *desktop = answers.desktop;
    if (!choose_answer("Desktop", "Desktop environment or window manager:",
                       "desktop", &desktop) || same(desktop, answers.desktop))
        return;
    answers.desktop = desktop;
    answers.login_screen = same(desktop, "none") ? "none"
        : same(desktop, "gnome") ? "gdm" : same(desktop, "glasses") ? "lightdm"
        : "sddm";
}

static void configure_login_screen(void)
{
    choose_answer("Login screen", "How to log in after a start:", "login-screen",
                  &answers.login_screen);
}

static void configure_kernel(void)
{
    choose_answer("Kernel", "Linux kernel:", "kernel", &answers.kernel);
}

static void configure_graphics(void)
{
    choose_answer("Graphics", "Graphics driver:", "graphics", &answers.graphics);
}

static void configure_audio(void)
{
    choose_answer("Audio", "Sound server:", "audio", &answers.audio);
}

/* Set LIST to the values of those ITEMS that are on. */
static void take_chosen(List *list, const Item *items, int count)
{
    *list = (List) { 0 };
    for (int i = 0; i < count; i++)
        if (items[i].on)
            append(list, items[i].value);
}

static void configure_features(void)
{
    int count;
    Item *items = choice_items("feature", &count);
    for (int i = 0; i < count; i++)
        items[i].on = contains(&answers.features, items[i].value);
    if (choose_several("Features", "Parts of the system to turn on:", items, count))
        take_chosen(&answers.features, items, count);
}

static void configure_packages(void)
{
    int all_count, count = answers.packages.count;
    const Item *all = package_items(&all_count);
    Item *items = allocate((count + all_count) * sizeof *items);

    /* The chosen ones first: they can have a version, as in "name@1.2". */
    for (int i = 0; i < count; i++) {
        const char *name = answers.packages.at[i];
        items[i] = (Item) { name, "", .on = true };
        for (int j = 0; j < all_count; j++)
            if (same(all[j].value, name))
                items[i].text = all[j].text;
    }
    for (int i = 0; i < all_count; i++)
        if (!contains(&answers.packages, all[i].value))
            items[count++] = all[i];
    if (choose_several("Packages", "Programs for all users.  Type a name, or words "
                       "that describe it.", items, count))
        take_chosen(&answers.packages, items, count);
}


/*
 * Saved answers.
 */

static const char answers_title[] = "Answers";

/* Mount DEVICE, and save or load the files there.  Return what went wrong. */
static char *use_stick(const char *device, bool load, bool passwords)
{
    const char *directory = root_file("/media/answers");
    const char *mount[] = { "mount", "-o", "nosuid,nodev,noexec", device, directory,
                            NULL };
    const char *unmount[] = { "umount", directory, NULL };
    const char *answers_file = format("%s/praxis-answers.scm", directory);
    const char *passwords_file = format("%s/praxis-passwords.scm", directory);
    char *problem;

    mkdir(root_file("/media"), 0755);
    mkdir(directory, 0755);
    if (!run(mount, 60))
        return format("Cannot mount %s.", device);
    if (load) {
        problem = load_answers(answers_file);
        if (!problem && !access(passwords_file, F_OK))
            problem = load_credentials(passwords_file);
    } else {
        problem = save_answers(answers_file);
        if (!problem && passwords)
            problem = save_credentials(passwords_file);
    }
    if (!run(unmount, 60) && !problem)
        problem = format("Cannot unmount %s.", device);
    return problem;
}

static void configure_answers(void)
{
    enum { SAVE, SAVE_ALL, LOAD };
    static const Item actions[] = {
        [SAVE] = { "Save", "without passwords" },
        [SAVE_ALL] = { "Save all", "with passwords, readable by anyone who has the "
                       "stick", .warn = true },
        [LOAD] = { "Load", "replace the answers given so far" },
    };
    Devices all = list_devices(), disks = disks_of(&all);
    Devices sticks = { allocate(all.count * sizeof *sticks.at), 0 };
    bool removable = false;

    for (int i = 0; i < disks.count; i++)
        removable |= disks.at[i].hotplug;
    for (int i = 0; i < all.count; i++) {
        /* A stick can also have its file system without partitions. */
        const Device *device = &all.at[i];
        const Device *disk = same(device->type, "disk")
            ? find_device(&disks, device->path) : disk_of(&disks, device);
        if (disk && (disk->hotplug || !removable)
            && (same(device->fstype, "vfat") || same(device->fstype, "exfat")
                || same(device->fstype, "ext4")))
            sticks.at[sticks.count++] = *device;
    }
    if (!sticks.count) {
        tell(answers_title, "Connect a USB stick with a FAT, exFAT or ext4 file "
             "system, and try again.");
        return;
    }
    int action = choose(answers_title, "Save your answers, or load saved ones:",
                        actions, LENGTH(actions), 0);
    if (action < 0)
        return;
    int index = choose(answers_title, "USB stick:", device_items(&all, &sticks),
                       sticks.count, 0);
    if (index < 0)
        return;
    busy(answers_title, action == LOAD ? "Loading..." : "Saving...");
    const char *problem = use_stick(sticks.at[index].path, action == LOAD,
                                    action == SAVE_ALL);
    if (action == LOAD)
        use_keyboard_layout(answers.layout, answers.variant);
    tell(answers_title, problem ? problem : action == LOAD ? "Loaded your answers."
         : "Saved your answers.");
}


/*
 * Main menu.
 */

static const char *erase_complaint(const char *text)
{
    return same(text, "erase") ? NULL : "Type the word erase, or go back with Esc.";
}

static void add_erased(List *lines, const Devices *all, const char *path)
{
    const Device *device = find_device(all, path);
    append(lines, device ? format(WARN "  %s  %s" WARN, device->path,
                                  trim(describe(all, device))) : path);
}

static bool confirm_installation(void)
{
    Devices all = list_devices();
    List lines = { 0 };

    append(&lines, WARN "All data here will be lost:" WARN);
    append(&lines, "");
    if (answers.keep_partitions) {
        add_erased(&lines, &all, answers.root);
        if (same(answers.home, "zfs"))
            add_erased(&lines, &all, answers.home_partition);
    } else {
        add_erased(&lines, &all, answers.system_disk);
    }
    for (int i = 0; i < answers.storage_disks.count; i++)
        add_erased(&lines, &all, answers.storage_disks.at[i]);
    const char *users = users_text();
    append(&lines, format("\nHost name   %s\nUsers       %s\nDesktop     %s\n"
                          "Time zone   %s\nLanguage    %s\nKeyboard    %s\n",
                          answers.host_name, users ? users : "only root",
                          answers.desktop, answers.timezone, answers.locale,
                          keyboard_text()));
    append(&lines, "Type erase to install:");
    return ask("Install", join(&lines, "\n"), "", erase_complaint);
}

static bool ready_to_install(void)
{
    List found = problems();
    if (!found.count)
        return confirm_installation();
    tell("Install", format("Not ready yet:\n\n- %s", join(&found, "\n- ")));
    return false;
}

static bool confirm_quit(void)
{
    static const Item items[] = {
        { "Stay", "go on with the installer" }, { "Quit", "leave it" }
    };
    return choose("Quit", partitions_edited
                  ? "Only the partition editor may have changed a disk."
                  : "Nothing has been changed.", items, LENGTH(items), 0) == 1;
}

static Item *network_item;

/* Return whether the entry changed. */
static bool update_network(void)
{
    const char *before = network_item->text;
    network_item->text = network_text();
    network_item->warn = same(network_item->text, "offline");
    return !same(before, network_item->text);
}

static const char *or_none(const List *list)
{
    return list->count ? join(list, ", ") : "none";
}

/* Let the user change the answers.  Return whether to install. */
bool main_menu(void)
{
    enum {
        KEYBOARD, NETWORK, DISKS, FILE_SYSTEMS, ENCRYPTION, HOST_NAME, USERS,
        ROOT_PASSWORD, DESKTOP, LOGIN_SCREEN, KERNEL, GRAPHICS, AUDIO, FEATURES,
        PACKAGES, TIMEZONE, LANGUAGE, ANSWERS, INSTALL, ENTRIES
    };
    static void (*const configure[])(void) = {
        [KEYBOARD] = configure_keyboard, [NETWORK] = configure_network,
        [DISKS] = configure_disks, [FILE_SYSTEMS] = configure_file_systems,
        [ENCRYPTION] = configure_encryption, [HOST_NAME] = configure_host_name,
        [USERS] = configure_users, [ROOT_PASSWORD] = configure_root_password,
        [DESKTOP] = configure_desktop, [LOGIN_SCREEN] = configure_login_screen,
        [KERNEL] = configure_kernel, [GRAPHICS] = configure_graphics,
        [AUDIO] = configure_audio, [FEATURES] = configure_features,
        [PACKAGES] = configure_packages, [TIMEZONE] = configure_timezone,
        [LANGUAGE] = configure_locale, [ANSWERS] = configure_answers,
    };
    int last = KEYBOARD;

    for (;;) {
        const char *users = users_text();
        bool no_disk = !answers.system_disk && !answers.keep_partitions;
        bool no_passphrase = encrypted() && !answers.passphrase;
        Item entries[] = {
            [KEYBOARD] = { "Keyboard", keyboard_text() },
            [NETWORK] = { "Network", "" },
            [DISKS] = { "Disks", disks_text(), .warn = no_disk, .gap = true },
            [FILE_SYSTEMS] = { "File systems", zfs_root()
                ? "zfs, experimental" : format(
                "%s%s", answers.root_type, same(answers.home, "zfs")
                ? ", ZFS for /home" : "") },
            [ENCRYPTION] = { "Encryption", no_passphrase ? "passphrase not set"
                             : answers.encryption, .warn = no_passphrase },
            [HOST_NAME] = { "Host name", answers.host_name, .gap = true },
            [USERS] = { "Users", users ? users : "none",
                        .warn = !users && !answers.root_password },
            [ROOT_PASSWORD] = { "Root password", answers.root_password
                                ? "set" : "disabled" },
            [DESKTOP] = { "Desktop", answers.desktop, .gap = true },
            [LOGIN_SCREEN] = { "Login screen", answers.login_screen },
            [KERNEL] = { "Kernel", answers.kernel },
            [GRAPHICS] = { "Graphics", answers.graphics },
            [AUDIO] = { "Audio", answers.audio },
            [FEATURES] = { "Features", or_none(&answers.features) },
            [PACKAGES] = { "Packages", or_none(&answers.packages) },
            [TIMEZONE] = { "Time zone", answers.timezone, .gap = true },
            [LANGUAGE] = { "Language", answers.locale },
            [ANSWERS] = { "Answers", "save to a USB stick, or load", .gap = true },
            [INSTALL] = { "Install", "check everything, then install" },
        };
        Item shown[ENTRIES];
        int kinds[ENTRIES], count = 0, start = 0;
        for (int i = 0; i < ENTRIES; i++) {
            /* The offline ISO cannot download other packages. */
            if (offline && (i == NETWORK || i == PACKAGES))
                continue;
            if (i == last)
                start = count;
            if (i == NETWORK)
                network_item = &shown[count];
            shown[count] = entries[i];
            kinds[count++] = i;
        }
        if (!offline) {
            update_network();
            idle = update_network;
        }
        escape_label = "quit";
        int index = choose("", "Nothing is erased until you choose Install and "
                           "confirm.", shown, count, start);
        escape_label = "back";
        idle = NULL;
        network_item = NULL;

        if (index < 0) {
            if (confirm_quit())
                return false;
        } else if ((last = kinds[index]) != INSTALL) {
            configure[last]();
        } else if (ready_to_install()) {
            return true;
        }
    }
}
