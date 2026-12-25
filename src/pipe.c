/* What stands after a command: | grep, head, wc, more, ask, and > FILE. A filter keeps a line at most, never a whole
 * text, so any size passes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os.h"

enum { GREP, HEAD, WC, MORE, ASK };

static struct {
    struct stage {
        int kind;
        char word[64];           /* grep: what to look for, in small letters */
        unsigned char back[64];  /* grep: how much of the word still stands after a miss */
        size_t seen;             /* grep: how much of it the line has so far */
        int not, matched, cut;   /* grep */
        long lines, words, bytes, limit;
        int in_word;
        char line[OS_LINE_MAX];  /* grep: the line until it matches; ask: the question */
        size_t n;
    } stage[4];
    int stages, open;
    char path[OS_PATH_MAX];      /* of > ; "" = the screen */
    int append, writing;
    fs_writer w;
    int row, col, rows, cols, quit; /* more */
    char last;
} pp;

size_t pipe_ram(void)
{
    return sizeof pp;
}

int pipe_active(void)
{
    return pp.open;
}

static int small(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

const char *pipe_filter(int argc, char **argv)
{
    static const char *const names[] = { "grep", "head", "wc", "more", "ask" };
    int kind = 0;
    while (kind <= ASK && strcmp(argv[0], names[kind]))
        kind++;
    if (kind == ASK && term_captured())
        return "not inside another command";
    if (kind > ASK)
        return "after | only grep, head, wc, more or ask can stand";
    if (pp.stages == 4)
        return "too many | (4 at most)";
    if (pp.stages && pp.stage[pp.stages - 1].kind >= MORE)
        return "more and ask must be the last";
    struct stage *s = &pp.stage[pp.stages];
    memset(s, 0, sizeof *s);
    s->kind = kind;
    if (kind == GREP) {
        s->not = argc > 1 && !strcmp(argv[1], "-v");
        if (argc != 2 + s->not || !argv[argc - 1][0])
            return "needs one WORD (or \"SOME WORDS\")";
        const char *word = argv[argc - 1];
        if (strlen(word) >= sizeof s->word)
            return "the word is too long";
        for (size_t i = 0; word[i]; i++)
            s->word[i] = (char)small(word[i]);
        for (size_t i = 1, k = 0; s->word[i]; i++) {
            while (k && s->word[i] != s->word[k])
                k = s->back[k - 1];
            k += s->word[i] == s->word[k];
            s->back[i] = (unsigned char)k;
        }
    } else if (kind == HEAD) {
        s->limit = argc > 1 ? atol(argv[1]) : 10;
        if (argc > 2 || s->limit <= 0)
            return "needs a number of lines";
    } else if (kind == ASK) {
        for (int i = 1; i < argc; i++)
            s->n += (size_t)snprintf(s->line + s->n, sizeof s->line - s->n, "%s%s", i > 1 ? " " : "", argv[i]);
    } else if (argc > 1) {
        return "takes no words here";
    }
    pp.stages++;
    return NULL;
}

void pipe_drop(void)
{
    pp.stages = 0;
}

/* ---- the end of the line: a file or the screen ---- */

static void open_file(void)
{
    pp.writing = 1;
    if (fs_begin(&pp.w, pp.path) == PLAT_OK && pp.append && fs_append_file(&pp.w, pp.path) == PLAT_ENOENT)
        pp.w.err = PLAT_OK;
}

static void deliver(const char *s, size_t n)
{
    if (!n)
        return;
    if (pp.path[0]) {
        if (!pp.writing) /* only now: the command itself may have had a file to write */
            open_file();
        fs_put(&pp.w, s, n);
        return;
    }
    pp.last = s[n - 1];
    char clean[128];
    while (n) {
        size_t part = n < sizeof clean ? n : sizeof clean;
        for (size_t i = 0; i < part; i++)
            clean[i] = term_plain(s[i]);
        term_raw(clean, part);
        s += part;
        n -= part;
    }
}

/* ---- filters ---- */

static void feed(int i, const char *s, size_t n);

static void grep_char(int i, struct stage *s, char c)
{
    if (c == '\n') {
        if (s->not && !s->matched) {
            feed(i + 1, s->line, s->n);
            feed(i + 1, s->cut ? "...\n" : "\n", s->cut ? 4 : 1);
        } else if (!s->not && s->matched) {
            feed(i + 1, "\n", 1);
        }
        s->n = s->seen = 0;
        s->matched = s->cut = 0;
        return;
    }
    if (s->matched) {
        if (!s->not)
            feed(i + 1, &c, 1); /* the rest of a wanted line goes straight on */
        return;
    }
    if (s->n < sizeof s->line)
        s->line[s->n++] = c;
    else
        s->cut = 1;
    while (s->seen && small(c) != s->word[s->seen])
        s->seen = s->back[s->seen - 1];
    s->seen += small(c) == s->word[s->seen];
    if (s->word[s->seen])
        return;
    s->matched = 1;
    if (!s->not) {
        feed(i + 1, s->line, s->n);
        if (s->cut) {
            feed(i + 1, "...", 3);
            feed(i + 1, s->word, s->seen);
        }
    }
}

static void more(int i, const char *s, size_t n)
{
    if (pp.path[0] || term_captured() == 2) { /* nobody to wait for */
        feed(i + 1, s, n);
        return;
    }
    size_t from = 0;
    for (size_t at = 0; at < n && !pp.quit; at++) {
        pp.col = s[at] == '\n' ? 0 : pp.col + 1;
        if (pp.col && pp.col <= pp.cols)
            continue;
        pp.col = pp.col != 0; /* a long line went on to the next row */
        if (++pp.row < pp.rows - 1)
            continue;
        feed(i + 1, s + from, at + 1 - from);
        from = at + 1;
        static const char bar[] = "\x1b[7m-- space: more, Enter: one line, q: stop --\x1b[0m";
        term_raw(bar, sizeof bar - 1);
        int k = plat_read_key();
        term_raw("\r\x1b[K", 4);
        pp.quit = k == 'q' || k == 3 || k == 27 || k == KEY_EOF;
        pp.row = k == KEY_ENTER || k == KEY_DOWN || k == 'j' ? pp.rows - 2 : 0;
    }
    if (!pp.quit)
        feed(i + 1, s + from, n - from);
}

static void feed(int i, const char *text, size_t n)
{
    if (i == pp.stages) {
        deliver(text, n);
        return;
    }
    struct stage *s = &pp.stage[i];
    if (s->kind == GREP) {
        for (size_t at = 0; at < n; at++)
            grep_char(i, s, text[at]);
    } else if (s->kind == HEAD) {
        size_t at = 0;
        while (at < n && s->lines < s->limit)
            s->lines += text[at++] == '\n';
        if (at)
            feed(i + 1, text, at);
    } else if (s->kind == WC) {
        for (size_t at = 0; at < n; at++) {
            int space = text[at] == ' ' || text[at] == '\n' || text[at] == '\t';
            s->lines += text[at] == '\n';
            s->words += !space && !s->in_word;
            s->in_word = !space;
        }
        s->bytes += (long)n;
    } else if (s->kind == MORE) {
        more(i, text, n);
    } else {
        ask_feed(text, n);
    }
}

static void sink(const char *s, size_t n)
{
    feed(0, s, n);
}

/* ---- start and end ---- */

void pipe_start(const char *path, int append)
{
    snprintf(pp.path, sizeof pp.path, "%s", path ? path : "");
    pp.append = append;
    pp.writing = pp.quit = pp.row = pp.col = 0;
    pp.last = '\n';
    plat_screen_size(&pp.rows, &pp.cols);
    pp.open = 1;
    if (pp.stages && pp.stage[pp.stages - 1].kind == ASK)
        ask_begin();
    term_failed();
    term_pipe(sink);
}

int pipe_end(void)
{
    term_pipe(NULL);
    int failed = term_failed(), r = PLAT_OK;
    for (int i = 0; i < pp.stages; i++) {
        struct stage *s = &pp.stage[i];
        char text[64];
        if (s->kind == GREP && s->n)
            grep_char(i, s, '\n'); /* a last line without its end */
        if (s->kind == WC)
            feed(i + 1, text, (size_t)snprintf(text, sizeof text, "%ld lines, %ld words, %ld bytes\n",
                                               s->lines, s->words, s->bytes));
    }
    if (pp.path[0] && failed) {
        if (pp.writing)
            fs_abort(&pp.w);
        r = PIPE_FAILED;
    } else if (pp.path[0]) {
        if (!pp.writing)
            open_file();
        r = fs_commit(&pp.w);
    } else if (pp.last != '\n') {
        term_raw("\n", 1);
    }
    const char *question = pp.stages && pp.stage[pp.stages - 1].kind == ASK ? pp.stage[pp.stages - 1].line : NULL;
    pp.stages = pp.open = 0;
    if (question && !failed)
        ask_piped(question);
    return r;
}
