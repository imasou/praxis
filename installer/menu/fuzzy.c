/* SPDX-License-Identifier: GPL-3.0-or-later */

/* Fuzzy matching: the letters of a word must appear in the text in the same
   order.  Of all ways to match them, the best has the highest score: letters next
   to each other and at the start of words count more. */

#include "menu.h"

#include <ctype.h>
#include <limits.h>
#include <string.h>

enum {
    WORD = 64,
    MATCH = 16, GAP_START = 3, GAP = 1,
    START = 10, BOUNDARY = 8, CONSECUTIVE = 5,
    IN_VALUE = 20,                      /* names count more than descriptions */
    NONE = INT_MIN / 2
};

static int bonus_at(const char *text, int i)
{
    if (i == 0)
        return START;
    unsigned char before = text[i - 1], here = text[i];
    return (before < 0x80 && !isalnum(before) && isalnum(here))
        || (!isdigit(before) && isdigit(here)) ? BOUNDARY : 0;
}

/* Return the score of the WORD of length M in TEXT, or NONE if its letters are
   not there or too scattered to mean it.  Set AT to their positions. */
static int match_word(const char *word, int m, const char *text, int *at)
{
    static int score[WORD][FUZZY_TEXT];    /* with letter i matched at j */
    static int run_bonus[WORD][FUZZY_TEXT];
    static short previous[WORD][FUZZY_TEXT];
    int n = strnlen(text, FUZZY_TEXT), first = -1;

    for (int i = 0, j = 0; i < m; i++, j++) {
        while (j < n && tolower((unsigned char) text[j]) != word[i])
            j++;
        if (j >= n)
            return NONE;
        if (first < 0)
            first = j;
    }

    int best = NONE, best_end = 0;
    for (int i = 0; i < m; i++) {
        /* The best way to match the letters before i, up to j - 2. */
        int gap = NONE, gap_at = 0;
        for (int j = first; j < n; j++) {
            score[i][j] = NONE;
            if (i && j >= first + 2) {
                int start = score[i - 1][j - 2];
                gap = gap > NONE ? gap - GAP : NONE;
                if (start > NONE && start - GAP_START >= gap) {
                    gap = start - GAP_START;
                    gap_at = j - 2;
                }
            }
            if (tolower((unsigned char) text[j]) != word[i])
                continue;
            int bonus = bonus_at(text, j);
            if (i == 0) {
                score[i][j] = MATCH + 2 * bonus;
                run_bonus[i][j] = bonus;
                previous[i][j] = -1;
            } else {
                if (gap > NONE) {
                    score[i][j] = gap + MATCH + bonus;
                    run_bonus[i][j] = bonus;
                    previous[i][j] = gap_at;
                }
                int before = j > first ? score[i - 1][j - 1] : NONE;
                if (before > NONE) {
                    int run = run_bonus[i - 1][j - 1];
                    int add = bonus > run ? bonus : run;
                    if (add < CONSECUTIVE)
                        add = CONSECUTIVE;
                    if (before + MATCH + add >= score[i][j]) {
                        score[i][j] = before + MATCH + add;
                        run_bonus[i][j] = add;
                        previous[i][j] = j - 1;
                    }
                }
            }
            if (i == m - 1 && score[i][j] > best) {
                best = score[i][j];
                best_end = j;
            }
        }
    }
    if (best < m * MATCH)
        return NONE;
    for (int i = m - 1, j = best_end; i >= 0; j = previous[i--][j])
        at[i] = j;
    return best;
}

/* Return how well QUERY matches an entry, or a negative number if it does not.
   Every word of it must be in the name VALUE or the description TEXT.  Unless
   NULL, set the marks to the matched bytes. */
int fuzzy_match(const char *query, const char *value, const char *text,
                bool *value_marks, bool *text_marks)
{
    int total = 0;
    if (value_marks)
        memset(value_marks, 0, FUZZY_TEXT);
    if (text_marks)
        memset(text_marks, 0, FUZZY_TEXT);

    while (*(query += strspn(query, " "))) {
        char word[WORD];
        int length = 0, at[WORD], text_at[WORD];
        for (; *query && *query != ' '; query++)
            if (length < WORD)
                word[length++] = tolower((unsigned char) *query);

        int in_value = match_word(word, length, value, at);
        int in_text = match_word(word, length, text, text_at);
        /* Long descriptions have most letters somewhere. */
        if (in_text > NONE
            && text_at[length - 1] - text_at[0] > length + length / 3)
            in_text = NONE;
        if (in_value > NONE)
            in_value += IN_VALUE;
        if (in_value <= NONE && in_text <= NONE)
            return -1;

        bool use_value = in_value >= in_text;
        bool *marks = use_value ? value_marks : text_marks;
        total += (use_value ? in_value : in_text) + 1000;
        for (int i = 0; marks && i < length; i++)
            marks[use_value ? at[i] : text_at[i]] = true;
    }
    return total;
}
