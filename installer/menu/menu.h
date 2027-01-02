/* SPDX-License-Identifier: GPL-3.0-or-later */

/* The program is short-lived: it never frees the memory it uses. */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#define LENGTH(array) ((int) (sizeof(array) / sizeof *(array)))

typedef struct {
    char **at;
    int count;
} List;

/* util.c */

void *allocate(size_t size);
void *grow(void *array, int count, size_t size);
char *format(const char *template, ...) __attribute__((format(printf, 1, 2)));
void append(List *list, const char *text);
bool contains(const List *list, const char *text);
char *join(const List *list, const char *separator);
bool same(const char *a, const char *b);
bool starts_with(const char *text, const char *prefix);
char *trim(const char *text);
int decode(const char **text);
char *read_file(const char *path, size_t limit);
List lines_of(const char *text);
_Noreturn void fail(const char *template, ...)
    __attribute__((format(printf, 1, 2)));

/* fuzzy.c */

enum { FUZZY_TEXT = 512 };

int fuzzy_match(const char *query, const char *value, const char *text,
                bool *value_marks, bool *text_marks);

/* sexp.c: the part of Scheme's notation that the files of answers use */

typedef struct Value {
    enum { NIL, PAIR, STRING, SYMBOL, NUMBER, BOOLEAN } type;
    char *text;
    long number;
    struct Value *head, *tail;
} Value;

Value *read_value(const char *text);
void write_string(FILE *file, const char *text);

/* tui.c */

/* Around parts of a text: show them as a warning. */
#define WARN "\1"

typedef struct {
    const char *value, *text;
    bool on;                            /* chosen, in choose_several */
    bool warn;
    bool gap;                           /* leave a line free before it */
} Item;

/* These return a negative number, false or NULL if the user goes back. */
int choose(const char *title, const char *text, const Item *items, int count,
           int start);
bool choose_several(const char *title, const char *text, Item *items,
                    int count);
char *ask(const char *title, const char *text, const char *initial,
          const char *(*complaint)(const char *));
char *ask_hidden(const char *title, const char *text,
                 const char *(*complaint)(const char *));
void tell(const char *title, const char *text);
void busy(const char *title, const char *text);

extern const char *escape_label;        /* what Escape does */
extern bool (*idle)(void);              /* called every second; true: draw again */

void open_terminal(void);
void close_terminal(void);

/* machine.c */

typedef struct {
    const char *kname, *parent, *path, *model, *type, *fstype, *label,
        *parttype, *pttype;
    long gib;
    bool read_only, mounted, hotplug;
} Device;

typedef struct {
    Device *at;
    int count;
} Devices;

char *capture(const char *const command[], const char *input, int seconds);
bool run(const char *const command[], int seconds);
bool run_on_terminal(const char *const command[]);
const char *root_file(const char *path);
const char *data_file(const char *name);

Devices list_devices(void);
Devices disks_of(const Devices *devices);
Devices partitions_of(const Devices *devices, const Devices *disks);
const Device *find_device(const Devices *devices, const char *path);
const Device *disk_of(const Devices *disks, const Device *partition);
bool is_esp(const Device *partition);
char *describe(const Devices *devices, const Device *device);

const char *detect_graphics(void);
void use_keyboard_layout(const char *layout, const char *variant);
char *hash_password(const char *password);

typedef enum { CHECKING, ONLINE, OFFLINE } Network;
Network network_state(void);
bool wait_for_network(int seconds);

typedef struct {
    char *name, *security;
} WifiNetwork;

int list_wifi(WifiNetwork **networks);
bool connect_wifi(const char *name, const char *password);
void write_wifi_connection(FILE *file, const char *name, const char *password);

/* answers.c */

typedef struct {
    char *name, *comment;
    bool admin;
} User;

typedef struct {
    char *user, *hash;
} Password;

typedef struct {
    const char *host_name, *timezone, *locale, *layout, *variant, *desktop,
        *login_screen, *kernel, *graphics, *audio;
    List features, packages;
    User *users;
    int user_count;
    const char *system_disk;
    long root_size;                     /* GiB, on the system disk */
    bool keep_partitions;               /* use the next three instead of a disk */
    const char *esp, *root, *home_partition;
    const char *root_type, *home, *encryption;
    List storage_disks;
    const char *storage_layout;

    const char *passphrase, *root_password; /* the second is a hash */
    Password *passwords;
    int password_count;
    const char *wifi_name, *wifi_password;
} Answers;

typedef struct {
    const char *kind, *value, *text;
} Choice;

enum { MINIMUM_ROOT = 40, MINIMUM_HOME = 10 }; /* GiB */

extern Answers answers;
extern bool offline;                    /* this is the offline ISO */

void set_defaults(void);
const Choice *choices(const char *kind, int *count);
int storage_layouts(int disks, Item *items);
bool zfs_root(void);
bool encrypted(void);
const char *password_of(const char *user);
void set_password(const char *user, const char *hash);

const List *timezones(void);
const List *locales(void);
Item *keyboard_layouts(int *count);
Item *package_items(int *count);
const char *country(const char *code, size_t length);

const char *host_name_complaint(const char *name);
const char *user_name_complaint(const char *name);
const char *comment_complaint(const char *comment);
const char *passphrase_complaint(const char *passphrase);

List problems(void);

/* These return what went wrong, or NULL. */
char *load_answers(const char *path);
char *load_credentials(const char *path);
char *save_answers(const char *path);
char *save_credentials(const char *path);
char *write_results(const char *directory);

/* screens.c */

bool main_menu(void);
