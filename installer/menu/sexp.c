/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "menu.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

enum { DEEPEST = 50 };

static Value *make(int type)
{
    Value *value = allocate(sizeof *value);
    value->type = type;
    return value;
}

static void skip_space(const char **s)
{
    for (;;) {
        *s += strspn(*s, " \t\r\n\f");
        if (**s != ';')
            return;
        *s += strcspn(*s, "\n");
    }
}

static char *encode(char *end, unsigned code)
{
    if (code < 0x80) {
        *end++ = code;
    } else if (code < 0x800) {
        *end++ = 0xc0 | code >> 6;
        *end++ = 0x80 | (code & 0x3f);
    } else if (code < 0x10000) {
        *end++ = 0xe0 | code >> 12;
        *end++ = 0x80 | (code >> 6 & 0x3f);
        *end++ = 0x80 | (code & 0x3f);
    } else {
        *end++ = 0xf0 | code >> 18;
        *end++ = 0x80 | (code >> 12 & 0x3f);
        *end++ = 0x80 | (code >> 6 & 0x3f);
        *end++ = 0x80 | (code & 0x3f);
    }
    return end;
}

/* Read the rest of a string, after its opening quote. */
static Value *read_string(const char **s)
{
    Value *value = make(STRING);
    char *end = value->text = allocate(strlen(*s) + 1);

    while (**s != '"') {
        const char *start = *s;
        int code = decode(s);
        if (code <= 0)
            return NULL;
        if (code != '\\') {
            end = mempcpy(end, start, *s - start);
            continue;
        }
        static const char names[] = "abtnvfr\\\"", meanings[] = "\a\b\t\n\v\f\r\\\"";
        char escape = *(*s)++;
        const char *name = escape ? strchr(names, escape) : NULL;
        int digits = escape == 'x' ? 2 : escape == 'u' ? 4 : escape == 'U' ? 6 : 0;
        if (name) {
            *end++ = meanings[name - names];
        } else if (digits) {
            unsigned number = 0;
            for (int i = 0; i < digits; i++, ++*s) {
                if (!isxdigit((unsigned char) **s))
                    return NULL;
                number = number * 16 + (isdigit((unsigned char) **s) ? **s - '0'
                                        : tolower((unsigned char) **s) - 'a' + 10);
            }
            if (!number || number > 0x10ffff
                || (number >= 0xd800 && number < 0xe000))
                return NULL;
            end = encode(end, number);
        } else {
            return NULL;
        }
    }
    ++*s;
    return value;
}

static Value *read_one(const char **s, int depth)
{
    skip_space(s);
    if (depth > DEEPEST)
        return NULL;
    if (**s == '"') {
        ++*s;
        return read_string(s);
    }
    if (**s == '(') {
        ++*s;
        Value *list = make(NIL), **end = &list;
        for (;;) {
            skip_space(s);
            if (**s == ')') {
                ++*s;
                return list;
            }
            if (**s == '.' && end != &list && strchr(" \t\r\n(\"", (*s)[1])) {
                ++*s;
                if (!(*end = read_one(s, depth + 1)))
                    return NULL;
                skip_space(s);
                return *(*s)++ == ')' ? list : NULL;
            }
            Value *pair = make(PAIR);
            if (!(pair->head = read_one(s, depth + 1)))
                return NULL;
            pair->tail = *end;
            *end = pair;
            end = &pair->tail;
        }
    }

    size_t length = strcspn(*s, " \t\r\n\f()\";");
    if (!length)
        return NULL;
    char *text = format("%.*s", (int) length, *s), *rest;
    *s += length;
    if (same(text, "#t") || same(text, "#f")) {
        Value *value = make(BOOLEAN);
        value->number = text[1] == 't';
        return value;
    }
    errno = 0;
    long number = strtol(text, &rest, 10);
    Value *value = make(*rest || errno ? SYMBOL : NUMBER);
    value->number = number;
    value->text = text;
    return value;
}

/* Return the only value in TEXT, or NULL if it is not valid. */
Value *read_value(const char *text)
{
    Value *value = read_one(&text, 0);
    if (value)
        skip_space(&text);
    return *text ? NULL : value;
}

void write_string(FILE *file, const char *text)
{
    fputc('"', file);
    for (; *text; text++)
        if (*text == '"' || *text == '\\')
            fprintf(file, "\\%c", *text);
        else if ((unsigned char) *text < ' ' || *text == 0x7f)
            fprintf(file, "\\x%02x", *text);
        else
            fputc(*text, file);
    fputc('"', file);
}
