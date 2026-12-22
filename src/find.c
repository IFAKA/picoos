/* find WORDS: the best 3 files for the words, one line of each. No index: every search reads every file, twice
 * (first to see how rare each word is, then to rank). A word of 4+ letters may have one typo (bitap, Wu-Manber).
 * Names that start with "." are never read: they hold the ssh key and settings. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "os.h"
#include "plat.h"

#define WORDS 8
#define WORD_MAX 31 /* a bit per letter in 32 bits */
#define RESULTS 3
#define LINE 256
#define SHOWN 50

typedef struct {
    uint32_t score;
    int line; /* 0 = only the name matched */
    char path[OS_PATH_MAX];
    char text[SHOWN + 1];
} hit;

static struct {
    int words, len[WORDS];
    uint32_t mask[WORDS][256];
    int lines[WORDS], exact_lines[WORDS]; /* first pass: how many lines have the word */
    int ranking, skipped, found, file, seen;
    uint32_t has[32];       /* first pass: the files with a hit inside; the others are not read again */
    hit top[RESULTS], best; /* best: of the file being read */
    char queue[4096];       /* paths still to read, each with its NUL */
    size_t head, tail;
    char dir[OS_PATH_MAX], path[OS_PATH_MAX];
    char buf[512], line[LINE];
} f;

static int letter(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c >= 128;
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/* 2 = the word is in s, 1 = it is there with one typo, 0 = not there. at: where it ends. */
static int match(int w, const char *s, int *at)
{
    const uint32_t *mask = f.mask[w];
    uint32_t end = 1u << (f.len[w] - 1), r0 = 0, r1 = 0, swap = 0;
    int typos = f.len[w] >= 4 && !f.exact_lines[w], found = 0; /* once spelled right somewhere, typos never count */
    for (int i = 0; s[i]; i++) {
        uint32_t m = mask[(unsigned char)s[i]];
        uint32_t old = r0;
        r0 = ((old << 1) | 1) & m;
        if (r0 & end) {
            *at = i;
            return 2;
        }
        if (!typos)
            continue;
        /* one wrong, extra, missing letter, or two letters swapped */
        r1 = (((r1 << 1) | 1) & m) | old | (old << 1) | (r0 << 1) | 1 | ((swap & m) << 1);
        swap = ((old << 1) | 1) & (m >> 1);
        if (!found && (r1 & end)) {
            found = 1;
            *at = i;
        }
    }
    return found;
}

static int rarity(int lines)
{
    int r = 20;
    while (lines > 1 && r > 1) {
        lines /= 2;
        r--;
    }
    return r;
}

/* 0 = not good enough to show. Order: words found, then exact ones, then rare ones, then word starts and names. */
static uint32_t score(const char *line, const char *name, int *first)
{
    int matched = 0, exact = 0, rare = 0, extra = 0, in_line = 0;
    *first = -1;
    for (int w = 0; w < f.words; w++) {
        int at = 0, named_at = 0;
        int here = line ? match(w, line, &at) : 0, named = match(w, name, &named_at);
        /* a word that is spelled right somewhere does not count as a typo anywhere */
        if (f.exact_lines[w]) {
            here = here == 2 ? 2 : 0;
            named = named == 2 ? 2 : 0;
        }
        int kind = here > named ? here : named;
        if (!kind)
            continue;
        matched++;
        exact += kind == 2;
        rare += rarity(f.exact_lines[w] ? f.exact_lines[w] : f.lines[w]);
        extra += 2 * (named != 0);
        if (here) {
            in_line++;
            int start = at - f.len[w] + 1;
            extra += here == 2 && (start == 0 || !letter((unsigned char)line[start - 1]));
            if (*first < 0 || start < *first)
                *first = start < 0 ? 0 : start;
        }
    }
    if (matched < (f.words + 1) / 2 || (line && !in_line))
        return 0;
    return (uint32_t)matched << 24 | (uint32_t)exact << 16 | (uint32_t)rare << 8 | (uint32_t)extra;
}

static void one_line(const char *name, int number)
{
    if (!f.ranking) {
        for (int w = 0; w < f.words; w++) {
            int at, kind = match(w, f.line, &at);
            f.lines[w] += kind != 0;
            f.exact_lines[w] += kind == 2;
            f.seen |= kind;
        }
        return;
    }
    int first;
    uint32_t s = score(f.line, name, &first);
    if (s <= f.best.score)
        return;
    f.best.score = s;
    f.best.line = number;
    int from = first > 20 ? first - 20 : 0;
    while (from > 0 && ((unsigned char)f.line[from] & 0xC0) == 0x80)
        from--; /* not in the middle of a UTF-8 letter */
    snprintf(f.best.text, sizeof f.best.text, "%.*s", SHOWN, f.line + from);
}

static void keep(const hit *h)
{
    int i = RESULTS;
    while (i > 0 && h->score > f.top[i - 1].score)
        i--;
    if (i == RESULTS)
        return;
    memmove(&f.top[i + 1], &f.top[i], (size_t)(RESULTS - 1 - i) * sizeof *h);
    f.top[i] = *h;
}

static void one_file(const char *path)
{
    const char *name = strrchr(path, '/') + 1;
    int i_file = f.file++, known = i_file < (int)(8 * sizeof f.has);
    uint32_t *bits = &f.has[known ? i_file / 32 : 0], bit = 1u << (i_file % 32);
    /* nothing inside: only the name can answer */
    int h = -1, empty = f.ranking && known && !(*bits & bit);
    if (empty) {
        f.best.score = 0;
        goto rank;
    }
    f.seen = 0;
    h = plat_open(path, PLAT_READ);
    if (h < 0) {
        f.skipped += !f.ranking;
        return;
    }
    f.best.score = 0;
    size_t len = 0;
    int number = 1;
    long n;
    while ((n = plat_read(h, f.buf, sizeof f.buf)) > 0) {
        if (memchr(f.buf, 0, (size_t)n))
            break; /* not text */
        for (long i = 0; i < n; i++) {
            char c = f.buf[i];
            if (c != '\n') {
                f.line[len++] = c == '\t' || c == '\r' ? ' ' : c;
                if (len < LINE - 1)
                    continue;
            }
            /* a long line is cut at its last space; the rest starts the next piece */
            size_t cut = len;
            if (c != '\n')
                while (cut > LINE / 2 && f.line[cut - 1] != ' ')
                    cut--;
            char moved = f.line[cut];
            f.line[cut] = '\0';
            one_line(name, number);
            f.line[cut] = moved;
            memmove(f.line, f.line + cut, len - cut);
            len -= cut;
            number += c == '\n';
        }
    }
    plat_close(h);
    if (len) {
        f.line[len] = '\0';
        one_line(name, number);
    }
    if (!f.ranking) {
        if (f.seen && known)
            *bits |= bit;
        return;
    }
rank:
    if (!f.best.score) { /* nothing inside: the name alone may still answer */
        int first;
        f.best.score = score(NULL, name, &first);
        f.best.line = 0;
        f.best.text[0] = '\0';
    }
    if (f.best.score) {
        snprintf(f.best.path, sizeof f.best.path, "%s", path);
        keep(&f.best);
        f.found = 1;
    }
}

/* queues what is in a folder; files are read later, so that no listing is open while we read */
static void entry(const char *name, const plat_info *info, void *ctx)
{
    (void)ctx;
    if (name[0] == '.' || (info->type != PLAT_FILE && info->type != PLAT_DIR))
        return;
    int n = snprintf(f.path, sizeof f.path, "%s/%s", strcmp(f.dir, "/") ? f.dir : "", name);
    if (f.head > sizeof f.queue / 2) { /* drop what is done */
        memmove(f.queue, f.queue + f.head, f.tail - f.head);
        f.tail -= f.head;
        f.head = 0;
    }
    if (n < 0 || (size_t)n >= sizeof f.path || f.tail + (size_t)n + 2 > sizeof f.queue) {
        f.skipped += !f.ranking;
        return;
    }
    f.queue[f.tail++] = info->type == PLAT_DIR ? 'd' : 'f';
    memcpy(f.queue + f.tail, f.path, (size_t)n + 1);
    f.tail += (size_t)n + 1;
}

static void walk(void)
{
    f.head = f.tail = 0;
    f.file = 0;
    snprintf(f.dir, sizeof f.dir, "/");
    for (;;) {
        if (plat_list(f.dir, entry, NULL) != PLAT_OK)
            f.skipped += !f.ranking;
        for (;;) {
            if (f.head == f.tail)
                return;
            int type = f.queue[f.head];
            snprintf(f.dir, sizeof f.dir, "%s", f.queue + f.head + 1);
            f.head += strlen(f.queue + f.head + 1) + 2;
            if (type == 'd')
                break;
            one_file(f.dir);
        }
    }
}

/* words that say nothing; they are searched only when there is nothing else */
static int filler(const char *w)
{
    static const char list[] = " a an the of in on to for my i is it and or did do about where what with that this ";
    char spaced[WORD_MAX + 3];
    size_t n = 0;
    spaced[n++] = ' ';
    for (; *w && n <= WORD_MAX; w++)
        spaced[n++] = (char)lower((unsigned char)*w);
    spaced[n++] = ' ';
    spaced[n] = '\0';
    return strstr(list, spaced) != NULL;
}

static void add_words(int argc, char **argv, int with_filler)
{
    for (int i = 1; i < argc && f.words < WORDS; i++) {
        if (!argv[i][0] || (!with_filler && filler(argv[i])))
            continue;
        int w = f.words++, len = (int)strlen(argv[i]);
        f.len[w] = len < WORD_MAX ? len : WORD_MAX;
        for (int j = 0; j < f.len[w]; j++) {
            int c = lower((unsigned char)argv[i][j]);
            f.mask[w][c] |= 1u << j;
            if (c >= 'a' && c <= 'z')
                f.mask[w][c - 32] |= 1u << j;
        }
    }
}

size_t find_ram(void)
{
    return sizeof f;
}

void find_cmd(int argc, char **argv)
{
    memset(&f, 0, sizeof f);
    add_words(argc, argv, 0);
    if (!f.words)
        add_words(argc, argv, 1);
    if (!f.words) {
        term_puts("find WORDS: search your files\n");
        return;
    }
    walk();
    f.ranking = 1;
    walk();
    for (int i = 0; i < RESULTS && f.top[i].score; i++) {
        term_text(f.top[i].path);
        if (f.top[i].line) {
            char number[16];
            snprintf(number, sizeof number, ":%d", f.top[i].line);
            term_puts(number);
            term_puts("\n  ");
            term_text(f.top[i].text);
        }
        term_putc('\n');
    }
    if (!f.found)
        term_puts("not found\n");
    if (f.skipped)
        term_puts("find: some files were not read\n");
}
