/* SPDX-License-Identifier: GPL-3.0-or-later */

/* The screens.  Each one has a title, a text, one widget and a line of key hints,
   and is drawn as a whole after every key.  It has to work on the Linux console,
   which has 16 colours and few symbols. */

#include "menu.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>

enum { WIDEST = 96, FIELD = 255 };      /* columns; bytes */

const char *escape_label = "back";
bool (*idle)(void);

static struct termios saved;
static volatile sig_atomic_t is_open;
static bool drop_input;


/*
 * Terminal.
 */

/* Calmer colours for the Linux console, whose own are hard to read. */
static const char palette[] =
    "\033]P015171c\033]P1e06c75\033]P298c379\033]P3e5c07b"
    "\033]P42b4a6f\033]P5c678dd\033]P66fb3c8\033]P7c9ced8"
    "\033]P8767e8e\033]P9e06c75\033]PA98c379\033]PBe5c07b"
    "\033]PC6b9bd2\033]PDc678dd\033]PE7fd0e6\033]PFffffff";
static bool console;

static void put_raw(const char *text, size_t length)
{
    while (length) {
        ssize_t done = write(STDOUT_FILENO, text, length);
        if (done < 0 && errno != EINTR)
            return;
        if (done > 0) {
            text += done;
            length -= done;
        }
    }
}

/* Also called by signal handlers. */
void close_terminal(void)
{
    static const char reset[] = "\033]R", leave[] =
        "\033[0m\033[?7h\033[?25h\033[2J\033[H\033[?1049l";
    if (!is_open)
        return;
    is_open = false;
    if (console)
        put_raw(reset, sizeof reset - 1);
    put_raw(leave, sizeof leave - 1);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
}

static void on_end(int signal)
{
    (void) signal;
    close_terminal();
    _exit(1);
}

static void on_resize(int signal)
{
    (void) signal;                      /* only interrupts poll */
}

void open_terminal(void)
{
    if (!isatty(STDOUT_FILENO) || tcgetattr(STDIN_FILENO, &saved))
        fail("the menu needs a terminal");
    console = same(getenv("TERM"), "linux");

    struct sigaction end = { .sa_handler = on_end };
    struct sigaction resize = { .sa_handler = on_resize };
    sigaction(SIGTERM, &end, NULL);
    sigaction(SIGHUP, &end, NULL);
    sigaction(SIGINT, &end, NULL);
    sigaction(SIGWINCH, &resize, NULL);

    struct termios raw = saved;
    raw.c_iflag &= ~(IXON | ICRNL | INLCR | IGNCR | ISTRIP);
    raw.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    is_open = true;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);

    if (console)
        put_raw(palette, sizeof palette - 1);
    static const char enter[] = "\033[?1049h\033[?7l\033[0m\033[2J";
    put_raw(enter, sizeof enter - 1);
}


/*
 * Keys.
 */

enum {
    KEY_NONE, KEY_TEXT, KEY_ENTER, KEY_ESCAPE, KEY_TAB, KEY_BACKSPACE, KEY_DELETE,
    KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_PAGE_UP,
    KEY_PAGE_DOWN, KEY_CLEAR, KEY_WORD, KEY_REDRAW
};

static char typed[5];                   /* the character of KEY_TEXT */

static bool wait_for_input(int milliseconds)
{
    struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };
    return poll(&input, 1, milliseconds) > 0;
}

static int read_byte(int milliseconds)
{
    unsigned char byte;
    if (!wait_for_input(milliseconds))
        return -1;
    ssize_t got = read(STDIN_FILENO, &byte, 1);
    if (got == 1)
        return byte;
    if (got < 0 && errno == EINTR)
        return -1;
    on_end(0);                          /* the terminal is gone */
    return -1;
}

/* Read the rest of a key, after Escape. */
static int read_sequence(void)
{
    enum { PAUSE = 50 };                /* the terminal sends it all at once */
    int byte = read_byte(PAUSE), number = 0;
    if (byte < 0)
        return KEY_ESCAPE;
    if (byte != '[' && byte != 'O')
        return KEY_NONE;                /* Alt and a letter */
    byte = read_byte(PAUSE);
    if (byte == '[') {                  /* F1 to F5 of the Linux console */
        read_byte(PAUSE);
        return KEY_NONE;
    }
    while (byte >= '0' && byte <= '?') {
        if (byte <= '9' && number < 1000)
            number = number * 10 + byte - '0';
        byte = read_byte(PAUSE);
    }
    switch (byte) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '~':
        switch (number) {
        case 1: case 7: return KEY_HOME;
        case 3: return KEY_DELETE;
        case 4: case 8: return KEY_END;
        case 5: return KEY_PAGE_UP;
        case 6: return KEY_PAGE_DOWN;
        }
    }
    return KEY_NONE;
}

/* Return the next key, or KEY_NONE after a while. */
static int read_key(void)
{
    int byte = read_byte(1000);
    switch (byte) {
    case -1: return KEY_NONE;
    case '\r': case '\n': return KEY_ENTER;
    case '\t': return KEY_TAB;
    case '\b': case 0x7f: return KEY_BACKSPACE;
    case 'C' - '@': return KEY_ESCAPE;
    case 'N' - '@': return KEY_DOWN;
    case 'P' - '@': return KEY_UP;
    case 'A' - '@': return KEY_HOME;
    case 'E' - '@': return KEY_END;
    case 'L' - '@': return KEY_REDRAW;
    case 'U' - '@': return KEY_CLEAR;
    case 'W' - '@': return KEY_WORD;
    case 0x1b: return read_sequence();
    }
    if (byte < ' ')
        return KEY_NONE;

    int length = byte < 0x80 ? 1 : byte < 0xe0 ? 2 : byte < 0xf0 ? 3 : 4;
    memset(typed, 0, sizeof typed);
    typed[0] = byte;
    for (int i = 1; i < length; i++) {
        if ((byte = read_byte(50)) < 0)
            return KEY_NONE;
        typed[i] = byte;
    }
    const char *text = typed;
    int code = decode(&text);
    return code >= 0xa0 || (code >= ' ' && code < 0x7f) ? KEY_TEXT : KEY_NONE;
}


/*
 * Drawing.
 */

enum { NORMAL, DIM, STRONG, ALERT, FOUND, BAR = 8 };

static const char *const styles[] = {
    [NORMAL] = "\033[0m", [DIM] = "\033[0;90m", [STRONG] = "\033[0;1m",
    [ALERT] = "\033[0;1;33m", [FOUND] = "\033[0;1;36m",
    [BAR + NORMAL] = "\033[0;1;37;44m", [BAR + DIM] = "\033[0;37;44m",
    [BAR + STRONG] = "\033[0;1;37;44m", [BAR + ALERT] = "\033[0;1;33;44m",
    [BAR + FOUND] = "\033[0;1;36;44m",
};

static char *frame;
static size_t frame_length;
static FILE *out;
static int rows, columns, width, left;
static int row;                         /* being drawn */
static bool tight;                      /* leave out empty lines */
static int cursor_row, cursor_column;

static void next_line(void)
{
    row++;
    if (row <= rows)
        fprintf(out, "\033[%d;1H%s\033[K\033[%dC", row, styles[NORMAL], left);
}

/* Draw TEXT in at most ROOM columns, and return how many it takes.  Bytes with
   MARKS are highlighted.  Labels of disks and names of networks can contain
   anything: replace what is not printable. */
static int put(int style, const char *text, int room, const bool *marks)
{
    int used = 0, total = 0;
    bool marked = false;

    if (row > rows || room <= 0)
        return 0;
    for (const char *s = text; *s && total <= room;) {
        int cells = wcwidth(decode(&s));
        total += cells < 0 ? 1 : cells;
    }
    int limit = total <= room ? room : room > 3 ? room - 3 : 0;

    fputs(styles[style], out);
    for (const char *s = text; *s;) {
        const char *start = s;
        int code = decode(&s), cells = code < 0 ? -1 : wcwidth(code);
        int needed = cells < 0 ? 1 : cells;
        if (used + needed > limit)
            break;
        bool mark = marks && start - text < FUZZY_TEXT && marks[start - text];
        if (mark != marked)
            fputs(styles[mark ? (style & BAR) + FOUND : style], out);
        marked = mark;
        if (cells < 0)
            fputc('?', out);
        else
            fwrite(start, 1, s - start, out);
        used += needed;
    }
    if (total > room) {
        fputs(styles[style], out);
        for (; used < room; used++)
            fputc('.', out);
    }
    return used;
}

static void pad(int count)
{
    if (row <= rows && count > 0)
        fprintf(out, "%*s", count, "");
}

static void put_right(int style, const char *text, int used)
{
    int length = strlen(text);
    if (used + length < width) {
        fputs(styles[NORMAL], out);
        pad(width - used - length);
        put(style, text, length, NULL);
    }
}

/* Break TEXT into lines of at most WIDTH columns. */
static List wrap(const char *text)
{
    List lines = { 0 };
    bool warn = false;
    while (*text) {
        const char *s = text, *space = NULL;
        bool starts_warn = warn, warn_at_space = warn;
        for (int used = 0; *s && *s != '\n';) {
            const char *start = s;
            int cells = *s == *WARN ? 0 : wcwidth(decode(&s));
            if (*start == *WARN) {
                s = start + 1;
                warn = !warn;
            }
            if (*start == ' ') {
                space = start;
                warn_at_space = warn;
            }
            used += cells < 0 ? 1 : cells;
            if (used > width && start > text) {
                if (space) {
                    s = space;
                    warn = warn_at_space;
                } else {
                    s = start;
                }
                break;
            }
        }
        append(&lines, format("%s%.*s", starts_warn ? WARN : "",
                              (int) (s - text), text));
        text = s + (*s == '\n' || (*s == ' ' && s == space));
    }
    return lines;
}

static void put_line(const char *text)
{
    int style = NORMAL;
    for (;;) {
        size_t length = strcspn(text, WARN);
        if (length)
            put(style, format("%.*s", (int) length, text), INT_MAX / 2, NULL);
        if (!text[length])
            return;
        style = style == NORMAL ? ALERT : NORMAL;
        text += length + 1;
    }
}

/* Read the size of the terminal, and return whether it changed. */
static bool resized(void)
{
    struct winsize size = { 0 };
    int old_rows = rows, old_columns = columns;
    ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
    rows = size.ws_row ? size.ws_row : 24;
    columns = size.ws_col ? size.ws_col : 80;
    return rows != old_rows || columns != old_columns;
}

/* Start a screen, and leave at least NEEDED rows below its text.  SCROLL is the
   first line of the text to show, if it does not fit. */
static void begin(const char *title, const char *text, int needed, int *scroll)
{
    enum { ROOMY = 27 };                /* rows for the main menu */
    resized();
    width = columns - 4 < WIDEST ? columns - 4 : WIDEST;
    if (width < 1)
        width = 1;
    left = (columns - width) / 2;
    if (left < 1)
        left = 1;

    if (!(out = open_memstream(&frame, &frame_length)))
        fail("out of memory");
    row = 0;
    tight = rows < ROOMY;
    cursor_row = 0;
    fputs("\033[?25l", out);

    if (!tight)
        next_line();
    next_line();
    int used = put(DIM, *title ? "Praxis installer / " : "Praxis installer",
                   width, NULL);
    put(STRONG, title, width - used, NULL);
    if (!tight)
        next_line();

    List lines = wrap(text);
    int room = rows - row - needed, none = 0;
    if (!scroll)
        scroll = &none;
    if (room < 1)
        room = 1;
    bool fits = lines.count <= room;
    if (!fits && room > 1)
        room--;
    int last = fits ? 0 : lines.count - room;
    if (*scroll > last)
        *scroll = last;
    if (*scroll < 0)
        *scroll = 0;
    for (int i = *scroll; i < lines.count && i < *scroll + room; i++) {
        next_line();
        put_line(lines.at[i]);
    }
    if (!fits) {
        next_line();
        put(ALERT, format("Lines %d to %d of %d: Page Up and Page Down show the "
                          "others", *scroll + 1, *scroll + room, lines.count),
            width, NULL);
    }
}

typedef struct {
    const char *key, *does;
} Hint;

static void finish(const Hint *hints, int count)
{
    while (row < rows - 1)
        next_line();
    next_line();
    int used = 0;
    for (int i = 0; i < count; i++) {
        if (used + 3 + (int) (strlen(hints[i].key) + strlen(hints[i].does)) > width)
            break;
        used += put(DIM, i ? "   " : "", width, NULL);
        used += put(NORMAL, hints[i].key, width, NULL);
        used += put(DIM, format(" %s", hints[i].does), width, NULL);
    }
    if (cursor_row && cursor_row <= rows)
        fprintf(out, "\033[%d;%dH%s\033[?25h", cursor_row, cursor_column,
                styles[NORMAL]);
    fclose(out);
    put_raw(frame, frame_length);
    free(frame);
}

/* Draw a line to type in, and put the cursor there. */
static void put_field(const char *text, int position, const char *hint, int room)
{
    next_line();
    put(FOUND, "> ", 2, NULL);
    /* Show the part around the cursor. */
    const char *start = text;
    for (;;) {
        int cells = 0;
        for (const char *s = start; s < text + position;) {
            int more = wcwidth(decode(&s));
            cells += more < 0 ? 1 : more;
        }
        cursor_column = left + 3 + cells;
        if (cells < room || start >= text + position)
            break;
        decode(&start);
    }
    cursor_row = row;
    put(*text ? NORMAL : DIM, *text ? start : hint, room, NULL);
}


/*
 * Editing.
 */

typedef struct {
    char text[FIELD + 1];
    int length, position;
} Field;

static int step_back(const Field *field, int position)
{
    while (position && (field->text[--position] & 0xc0) == 0x80)
        ;
    return position;
}

static void erase(Field *field, int from, int to)
{
    memmove(field->text + from, field->text + to, field->length - to + 1);
    field->length -= to - from;
    field->position = from;
}

/* Change FIELD according to KEY, and return whether it changed. */
static bool edit(Field *field, int key)
{
    int before = step_back(field, field->position), after = field->position;
    if (after < field->length) {
        const char *next = field->text + after;
        decode(&next);
        after = next - field->text;
    }
    switch (key) {
    case KEY_TEXT: {
        int length = strlen(typed);
        if (field->length + length > FIELD)
            return false;
        memmove(field->text + field->position + length,
                field->text + field->position, field->length - field->position + 1);
        memcpy(field->text + field->position, typed, length);
        field->length += length;
        field->position += length;
        return true;
    }
    case KEY_BACKSPACE:
        if (before == field->position)
            return false;
        erase(field, before, field->position);
        return true;
    case KEY_DELETE:
        if (after == field->position)
            return false;
        erase(field, field->position, after);
        return true;
    case KEY_CLEAR:
        if (!field->length)
            return false;
        erase(field, 0, field->length);
        return true;
    case KEY_WORD: {
        int start = field->position;
        while (start && field->text[start - 1] == ' ')
            start--;
        while (start && field->text[start - 1] != ' ')
            start--;
        if (start == field->position)
            return false;
        erase(field, start, field->position);
        return true;
    }
    case KEY_LEFT: field->position = before; return false;
    case KEY_RIGHT: field->position = after; return false;
    case KEY_HOME: field->position = 0; return false;
    case KEY_END: field->position = field->length; return false;
    }
    return false;
}

/* Wait for a key, or for another reason to draw the screen again, which gives
   KEY_NONE.  Keys pressed while the program was busy do not count: they were not
   meant for this screen. */
static int next_key(void)
{
    if (drop_input)
        tcflush(STDIN_FILENO, TCIFLUSH);
    drop_input = false;
    for (;;) {
        int key = read_key();
        bool news = idle && idle();
        if (key != KEY_NONE || news || resized())
            return key;
    }
}


/*
 * Lists.
 */

typedef struct {
    int index, score;
} Row;

static int by_score(const void *a, const void *b)
{
    const Row *first = a, *second = b;
    return first->score != second->score
        ? (first->score < second->score) - (first->score > second->score)
        : first->index - second->index;
}

/* Set FOUND to the items that match QUERY, the best first. */
static int filter(const char *query, const Item *items, int count, Row *found)
{
    int matches = 0;
    for (int i = 0; i < count; i++) {
        int score = 0;
        if (query[strspn(query, " ")]) {
            score = fuzzy_match(query, items[i].value, items[i].text, NULL, NULL);
            if (score < 0)
                continue;
            /* Among equals, the shortest name is closest to the query. */
            int length = strlen(items[i].value);
            score = score * 256 - (length < 255 ? length : 255);
        }
        found[matches++] = (Row) { i, score };
    }
    qsort(found, matches, sizeof *found, by_score);
    return matches;
}

static int text_width(const char *text)
{
    int cells = 0;
    while (*text) {
        int more = wcwidth(decode(&text));
        cells += more < 0 ? 1 : more;
    }
    return cells;
}

static void put_item(const Item *item, const char *query, bool current,
                     bool several, int name_width)
{
    bool value_marks[FUZZY_TEXT], text_marks[FUZZY_TEXT];
    int bar = current ? BAR : 0, used = 0;

    fuzzy_match(query, item->value, item->text, value_marks, text_marks);
    next_line();
    used += put(bar + NORMAL, " ", width, NULL);
    if (several)
        used += put(bar + (item->on ? FOUND : DIM), item->on ? "[x] " : "[ ] ",
                    width - used, NULL);
    int name = put(bar + NORMAL, item->value,
                   *item->text ? name_width : width - used, value_marks);
    used += name;
    if (*item->text) {
        used += put(bar + NORMAL, format("%*s", name_width - name + 2, ""),
                    width - used, NULL);
        used += put(bar + (item->warn ? ALERT : DIM), item->text, width - used,
                    text_marks);
    }
    if (current)
        put(BAR, format("%*s", width - used, ""), width - used, NULL);
}

static int choose_any(const char *title, const char *text, Item *items, int count,
                      int start, bool several)
{
    enum { COLUMN = 24 };               /* wider only if a name in view is */
    Field query = { 0 };
    Row *found = allocate(count * sizeof *found);
    int matches = filter("", items, count, found), top = 0, page = 1, longest = 0;
    int at = start >= 0 && start < count ? start : 0, gaps = 0;
    bool changed = false;

    for (int i = 0; i < count; i++) {
        int cells = text_width(items[i].value);
        longest = cells > longest ? cells : longest;
        gaps += items[i].gap;
    }

    for (;;) {
        if (!changed || !wait_for_input(0)) {
            if (changed) {
                matches = filter(query.text, items, count, found);
                /* Without a query, stay where the search led. */
                int stay = 0;
                for (int i = 0; !query.length && i < matches; i++)
                    if (found[i].index == start)
                        stay = i;
                at = top = stay;
                changed = false;
            }
            int chosen = 0;
            for (int i = 0; i < count; i++)
                chosen += items[i].on;

            begin(title, text, 9, NULL);
            next_line();
            const char *total = matches < count
                ? format("%d of %d", matches, count)
                : count > rows ? format("%d", count) : "";
            if (several)
                total = format("%d chosen%s%s", chosen, *total ? ", " : "", total);
            int room = width - 4 - (int) strlen(total);
            put_field(query.text, query.position, "type to search", room);
            put_right(DIM, total, 2 + (text_width(query.text) < room
                                       ? text_width(query.text) : room)
                      + (query.length ? 0 : (int) strlen("type to search")));
            if (!tight)
                next_line();

            page = rows - row - (tight ? 1 : 2);
            if (page < 1)
                page = 1;
            bool spaced = !query.length && count + gaps <= page;
            if (at < top)
                top = at;
            if (at >= top + page)
                top = at - page + 1;
            if (top > matches - page)
                top = matches > page ? matches - page : 0;
            int name_width = longest < COLUMN ? longest : COLUMN;
            for (int i = top; i < matches && i < top + page; i++) {
                int cells = text_width(items[found[i].index].value);
                name_width = cells > name_width ? cells : name_width;
            }
            if (name_width > width / 2)
                name_width = width / 2;
            for (int i = top; i < matches && i < top + page; i++) {
                const Item *item = &items[found[i].index];
                if (spaced && item->gap)
                    next_line();
                put_item(item, query.text, i == at, several, name_width);
            }
            if (!matches) {
                next_line();
                put(DIM, " Nothing matches.", width, NULL);
            }
            const Hint one[] = { { "Enter", "choose" }, { "Esc", escape_label },
                                 { "Up Down", "move" } };
            const Hint many[] = { { "Tab", "select" }, { "Enter", "done" },
                                  { "Esc", escape_label }, { "Up Down", "move" } };
            finish(several ? many : one, several ? LENGTH(many) : LENGTH(one));
        }

        int key = next_key();
        if (key == KEY_TEXT || key == KEY_BACKSPACE || key == KEY_CLEAR
            || key == KEY_WORD) {
            if (several && !query.length && key == KEY_TEXT && *typed == ' ')
                key = KEY_TAB;
            else {
                if (matches && !changed)
                    start = found[at].index;
                changed |= edit(&query, key);
                continue;
            }
        }
        if (changed && key != KEY_NONE) {
            matches = filter(query.text, items, count, found);
            at = top = 0;
            changed = false;
        }
        switch (key) {
        case KEY_UP: at = at ? at - 1 : matches - 1; break;
        case KEY_DOWN: at = at + 1 < matches ? at + 1 : 0; break;
        case KEY_PAGE_UP: at -= page; break;
        case KEY_PAGE_DOWN: at += page; break;
        case KEY_HOME: at = 0; break;
        case KEY_END: at = matches - 1; break;
        case KEY_TAB:
            if (several && matches) {
                items[found[at].index].on ^= true;
                at++;
            }
            break;
        case KEY_ESCAPE:
            if (!query.length)
                return -1;
            if (matches)
                start = found[at].index;
            changed = edit(&query, KEY_CLEAR);
            break;
        case KEY_ENTER:
            if (several)
                return 0;
            if (matches)
                return found[at].index;
        }
        if (at >= matches)
            at = matches - 1;
        if (at < 0)
            at = 0;
    }
}

int choose(const char *title, const char *text, const Item *items, int count,
           int start)
{
    return choose_any(title, text, (Item *) items, count, start, false);
}

/* Let the user change which of ITEMS are on. */
bool choose_several(const char *title, const char *text, Item *items, int count)
{
    return choose_any(title, text, items, count, 0, true) >= 0;
}


/*
 * Questions and messages.
 */

static char *ask_any(const char *title, const char *text, const char *initial,
                     const char *(*complaint)(const char *), bool hidden)
{
    Field field = { 0 };
    const char *problem = NULL;
    int scroll = 0;

    field.length = field.position =
        snprintf(field.text, sizeof field.text, "%.*s", FIELD, initial);
    for (;;) {
        begin(title, text, 6, &scroll);
        next_line();
        if (hidden) {
            char stars[FIELD + 1];
            int length = 0, position = 0;
            for (const char *s = field.text; *s; length++) {
                position += s < field.text + field.position;
                decode(&s);
            }
            memset(stars, '*', length);
            stars[length] = '\0';
            put_field(stars, position, "", width - 3);
        } else {
            put_field(field.text, field.position, "", width - 3);
        }
        next_line();
        if (problem) {
            next_line();
            put(ALERT, problem, width, NULL);
        }
        const Hint hints[] = { { "Enter", "continue" }, { "Esc", escape_label },
                               { "Ctrl-U", "clear" } };
        finish(hints, LENGTH(hints));

        int key = next_key();
        switch (key) {
        case KEY_ESCAPE: return NULL;
        case KEY_UP: scroll--; break;
        case KEY_DOWN: scroll++; break;
        case KEY_PAGE_UP: scroll -= 5; break;
        case KEY_PAGE_DOWN: scroll += 5; break;
        case KEY_ENTER:
            if (!complaint || !(problem = complaint(field.text)))
                return format("%s", field.text);
            break;
        default:
            if (edit(&field, key))
                problem = NULL;
        }
    }
}

/* Ask for a string, until COMPLAINT returns NULL for it. */
char *ask(const char *title, const char *text, const char *initial,
          const char *(*complaint)(const char *))
{
    return ask_any(title, text, initial, complaint, false);
}

char *ask_hidden(const char *title, const char *text,
                 const char *(*complaint)(const char *))
{
    return ask_any(title, text, "", complaint, true);
}

void tell(const char *title, const char *text)
{
    int scroll = 0;
    for (;;) {
        begin(title, text, 2, &scroll);
        const Hint hints[] = { { "Enter", "continue" } };
        finish(hints, LENGTH(hints));
        switch (next_key()) {
        case KEY_ENTER: case KEY_ESCAPE: return;
        case KEY_UP: scroll--; break;
        case KEY_DOWN: scroll++; break;
        case KEY_PAGE_UP: scroll -= 5; break;
        case KEY_PAGE_DOWN: scroll += 5; break;
        }
    }
}

/* Show TEXT while the program does something else. */
void busy(const char *title, const char *text)
{
    begin(title, text, 2, NULL);
    finish(NULL, 0);
    drop_input = true;
}
