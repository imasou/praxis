/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "menu.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

void fail(const char *template, ...)
{
    va_list arguments;
    close_terminal();
    fputs("error: ", stderr);
    va_start(arguments, template);
    vfprintf(stderr, template, arguments);
    va_end(arguments);
    fputc('\n', stderr);
    exit(2);
}

void *allocate(size_t size)
{
    void *memory = calloc(1, size ? size : 1);
    if (!memory)
        fail("out of memory");
    return memory;
}

/* Make room for one more element after COUNT. */
void *grow(void *array, int count, size_t size)
{
    /* The capacity is always a power of two. */
    if (count & (count - 1))
        return array;
    array = realloc(array, (count ? 2 * (size_t) count : 1) * size);
    if (!array)
        fail("out of memory");
    return array;
}

char *format(const char *template, ...)
{
    va_list arguments;
    char *text;
    va_start(arguments, template);
    if (vasprintf(&text, template, arguments) < 0)
        fail("out of memory");
    va_end(arguments);
    return text;
}

void append(List *list, const char *text)
{
    list->at = grow(list->at, list->count, sizeof *list->at);
    list->at[list->count++] = format("%s", text);
}

bool contains(const List *list, const char *text)
{
    for (int i = 0; i < list->count; i++)
        if (same(list->at[i], text))
            return true;
    return false;
}

char *join(const List *list, const char *separator)
{
    size_t length = 1;
    for (int i = 0; i < list->count; i++)
        length += strlen(list->at[i]) + strlen(separator);
    char *text = allocate(length), *end = text;
    for (int i = 0; i < list->count; i++)
        end = stpcpy(stpcpy(end, i ? separator : ""), list->at[i]);
    return text;
}

bool same(const char *a, const char *b)
{
    return a && b ? !strcmp(a, b) : a == b;
}

bool starts_with(const char *text, const char *prefix)
{
    return !strncmp(text, prefix, strlen(prefix));
}

char *trim(const char *text)
{
    while (isspace((unsigned char) *text))
        text++;
    size_t length = strlen(text);
    while (length && isspace((unsigned char) text[length - 1]))
        length--;
    return format("%.*s", (int) length, text);
}

/* Return the next character of the UTF-8 string *TEXT and move past it.  Return
   -1 for a byte that is not part of a valid character. */
int decode(const char **text)
{
    const unsigned char *s = (const unsigned char *) *text;
    int length = *s < 0x80 ? 1 : *s >= 0xc2 && *s < 0xe0 ? 2
        : (*s & 0xf0) == 0xe0 ? 3 : *s >= 0xf0 && *s < 0xf5 ? 4 : 0;
    int code = length == 1 ? *s : *s & (0x7f >> length);

    ++*text;
    for (int i = 1; i < length; i++) {
        if ((s[i] & 0xc0) != 0x80)
            return -1;
        code = code << 6 | (s[i] & 0x3f);
    }
    if (!length || (length == 3 && code < 0x800)
        || (length == 4 && (code < 0x10000 || code > 0x10ffff))
        || (code >= 0xd800 && code < 0xe000))
        return -1;
    *text += length - 1;
    return code;
}

/* Return the contents of the file PATH, or NULL with errno set. */
char *read_file(const char *path, size_t limit)
{
    FILE *file = fopen(path, "re");
    if (!file)
        return NULL;
    size_t length = 0, capacity = 4096;
    char *text = allocate(capacity);
    for (size_t got; (got = fread(text + length, 1, capacity - length - 1, file));) {
        length += got;
        if (length > limit) {
            fclose(file);
            errno = EFBIG;
            return NULL;
        }
        if (length + 1 == capacity && !(text = realloc(text, capacity *= 2)))
            fail("out of memory");
    }
    int error = ferror(file) ? EIO : 0;
    fclose(file);
    text[length] = '\0';
    errno = error;
    return error ? NULL : text;
}

List lines_of(const char *text)
{
    List lines = { 0 };
    while (*text) {
        size_t length = strcspn(text, "\n");
        lines.at = grow(lines.at, lines.count, sizeof *lines.at);
        lines.at[lines.count++] = format("%.*s", (int) length, text);
        text += length + (text[length] == '\n');
    }
    return lines;
}
