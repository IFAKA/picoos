/* Ctrl-O at the prompt: a letter on every file, directory, web address, IP and
 * name@host on the screen. The small letter types it, the capital acts on it. */
#include <stdio.h>
#include <string.h>

#include "glyphs.h"
#include "os.h"

#define COLS_MAX 80
#define ROWS_MAX 30
#define WORD_MAX (2 * COLS_MAX + 1) /* a Spanish letter is 2 bytes */

enum { NOT_A_TARGET, A_URL, AN_IP, A_LOGIN, A_FILE, A_DIR };

typedef struct {
    unsigned char row, col, len;
} spot;

static const char keys[] = "asdfghjklqwertyuiopzxcvbnm";

/* a cell holds ASCII, or the code of a glyph: the letters belong to words, lines and signs do not */
static int is_break(char c)
{
    int code = c & 127;
    return code == ' ' || (code > GLYPH_LETTERS && code < ' ') || (code > ' ' && strchr("()[]{}<>\"'`,;|", code));
}

static int is_ip(const char *s)
{
    int a, b, c, d, end = 0;
    return sscanf(s, "%3d.%3d.%3d.%3d%n", &a, &b, &c, &d, &end) == 4 && !s[end] &&
           a >= 0 && a < 256 && b >= 0 && b < 256 && c >= 0 && c < 256 && d >= 0 && d < 256;
}

/* What the word is. A file's ":12" is cut off it and returned in *line. */
static int classify(const char *cwd, char *word, char *path, int *line)
{
    *line = 0;
    if (!strncmp(word, "http://", 7) || !strncmp(word, "https://", 8) || !strncmp(word, "www.", 4))
        return A_URL;
    if (is_ip(word))
        return AN_IP;
    char *at = strchr(word, '@');
    if (at && at != word && at[1] && !strchr(word, '/'))
        return A_LOGIN;
    char *colon = strchr(word, ':');
    if (colon) {
        sscanf(colon + 1, "%d", line);
        *colon = '\0';
    }
    plat_info info;
    if (!strcmp(word, "/") || !strcmp(word, ".") || !strcmp(word, "..") || !*word ||
        fs_resolve(cwd, word, path) != PLAT_OK || plat_stat(path, &info) != PLAT_OK)
        return NOT_A_TARGET;
    return info.type == PLAT_DIR ? A_DIR : A_FILE;
}

static int cell_text(char cell, char *to) /* to holds 3 bytes; returns how many */
{
    int code = cell & 127;
    return glyph_utf8(code < ' ' && code ? glyph_unicode[code - 1] : (unsigned)code, to);
}

/* The word at cells[from..to), without the punctuation that ends a sentence. Returns its cells. */
static int take(const char *cells, int from, int to, char *word)
{
    while (to > from && strchr(".:!?", cells[to - 1] & 127))
        to--;
    size_t n = 0;
    for (int c = from; c < to; c++)
        n += (size_t)cell_text(cells[c], word + n);
    word[n] = '\0';
    return to - from;
}

/* The lowest targets get the first letters. */
static int find_spots(const char *cwd, spot *spots)
{
    char cells[COLS_MAX], word[WORD_MAX], path[OS_PATH_MAX];
    int count = 0, line;
    for (int r = ROWS_MAX - 1; r >= 0; r--) {
        int cols = plat_screen_row(r, cells, sizeof cells);
        for (int c = 0; c < cols && count < (int)sizeof keys - 1;) {
            if (is_break(cells[c])) {
                c++;
                continue;
            }
            int end = c;
            while (end < cols && !is_break(cells[end]))
                end++;
            int n = take(cells, c, end, word);
            if (n && classify(cwd, word, path, &line) != NOT_A_TARGET)
                spots[count++] = (spot){(unsigned char)r, (unsigned char)c, (unsigned char)n};
            c = end;
        }
    }
    return count;
}

static void put_at(int row, int col, char cell)
{
    char seq[32], shown[4];
    shown[cell_text(cell, shown)] = '\0';
    snprintf(seq, sizeof seq, "\x1b[%d;%dH\x1b[%dm%s\x1b[m", row + 1, col + 1, cell & 0x80 ? 7 : 0, shown);
    term_puts(seq);
}

int hints_run(const char *cwd, char *out, size_t n, int *line)
{
    spot spots[sizeof keys - 1];
    char under[sizeof keys - 1];
    char cells[COLS_MAX], word[WORD_MAX], path[OS_PATH_MAX];

    term_flush(); /* the screen must hold everything written so far */
    int count = find_spots(cwd, spots);
    if (!count)
        return HINT_NONE;
    term_puts("\x1b" "7");
    for (int i = 0; i < count; i++) {
        plat_screen_row(spots[i].row, cells, sizeof cells);
        under[i] = cells[spots[i].col];
        put_at(spots[i].row, spots[i].col, (char)(keys[i] | 0x80));
    }
    int k = term_key();
    for (int i = 0; i < count; i++)
        put_at(spots[i].row, spots[i].col, under[i]);
    term_puts("\x1b" "8");
    term_flush();

    int upper = k >= 'A' && k <= 'Z';
    const char *hit = k > 0 && k < 128 ? strchr(keys, upper ? k - 'A' + 'a' : k) : NULL;
    if (!hit || hit - keys >= count)
        return HINT_NONE;
    spot s = spots[hit - keys];
    plat_screen_row(s.row, cells, sizeof cells);
    take(cells, s.col, s.col + s.len, word);
    if (!upper) {
        snprintf(out, n, "%s", word);
        return HINT_TYPE;
    }
    switch (classify(cwd, word, path, line)) {
    case A_URL: snprintf(out, n, "web '%s'", word); return HINT_RUN;
    case AN_IP: snprintf(out, n, "ping %s", word); return HINT_RUN;
    case A_LOGIN: snprintf(out, n, "ssh %s", word); return HINT_TYPE; /* you press Enter */
    case A_DIR: snprintf(out, n, "cd '%s'", word); return HINT_RUN;
    case A_FILE: snprintf(out, n, "edit '%s'", word); return HINT_RUN;
    default: return HINT_NONE;
    }
}
