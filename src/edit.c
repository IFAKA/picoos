/* Full-screen editor over one buffer in the lent RAM, drawn with ANSI codes. */
#include <stdio.h>
#include <string.h>

#include "os.h"

#define TAB 4
#define CTRL(c) ((c) & 31)

static struct editor {
    size_t len, cur;
    size_t top, left; /* first visible line and column */
    size_t want;      /* column kept while moving up and down */
    int dirty;
    char msg[96];
    fs_writer writer;
    char text[EDIT_MAX + 1]; /* one spare byte to detect oversized files */
} *open_ed; /* in plat_lent() while the editor is open */
#define ed (*open_ed)
_Static_assert(sizeof ed <= PLAT_LENT, "the editor must fit in the lent RAM");
static int start_line; /* from edit_at */

size_t edit_ram(void)
{
    return sizeof ed;
}

static size_t line_start(size_t i)
{
    while (i > 0 && ed.text[i - 1] != '\n')
        i--;
    return i;
}

static size_t line_end(size_t i)
{
    while (i < ed.len && ed.text[i] != '\n')
        i++;
    return i;
}

static size_t next_col(size_t col, char c)
{
    return c == '\t' ? col + TAB - col % TAB : col + 1;
}

static size_t column_of(size_t pos)
{
    size_t col = 0;
    for (size_t i = line_start(pos); i < pos; i = term_next(ed.text, ed.len, i))
        col = next_col(col, ed.text[i]);
    return col;
}

static size_t pos_at_column(size_t start, size_t want)
{
    size_t col = 0, i = start;
    while (i < ed.len && ed.text[i] != '\n' && next_col(col, ed.text[i]) <= want) {
        col = next_col(col, ed.text[i]);
        i = term_next(ed.text, ed.len, i);
    }
    return i;
}

static void move_to(int row, int col)
{
    char seq[32];
    snprintf(seq, sizeof seq, "\x1b[%d;%dH", row, col);
    term_puts(seq);
}

static void draw(const char *name)
{
    int rows, cols;
    plat_screen_size(&rows, &cols);
    if (rows < 2) rows = 2;
    if (cols < 10) cols = 10;
    size_t height = (size_t)rows - 1, width = (size_t)cols;

    size_t line = 0;
    for (size_t i = 0; i < ed.cur; i++)
        line += ed.text[i] == '\n';
    size_t col = column_of(ed.cur);
    if (line < ed.top) ed.top = line;
    if (line >= ed.top + height) ed.top = line - height + 1;
    if (col < ed.left) ed.left = col;
    if (col >= ed.left + width) ed.left = col - width + 1;

    size_t i = 0;
    for (size_t skip = 0; skip < ed.top; skip++)
        i = line_end(i) + 1;

    term_puts("\x1b[?25l\x1b[H");
    for (size_t row = 0; row < height; row++) {
        if (i <= ed.len) {
            size_t c = 0;
            for (size_t after; i < ed.len && ed.text[i] != '\n'; i = after) {
                after = term_next(ed.text, ed.len, i);
                const char *shown = ed.text[i] == '\t' ? " " : term_cell(ed.text + i, after - i);
                for (size_t next = next_col(c, ed.text[i]); c < next; c++)
                    if (c >= ed.left && c < ed.left + width)
                        term_puts(shown);
            }
            i++;
        } else {
            term_putc('~');
        }
        term_puts("\x1b[K\r\n");
    }

    char status[160];
    int n = snprintf(status, sizeof status, "%.40s%s  %u bytes  Ln %u  %s",
                     name, ed.dirty ? " *" : "", (unsigned)ed.len,
                     (unsigned)(line + 1), ed.msg[0] ? ed.msg : "^S save ^Q quit");
    if (n >= (int)sizeof status) n = (int)sizeof status - 1;
    if (n >= cols) status[term_bytes(status, (size_t)n, (size_t)cols - 1)] = '\0';
    term_puts("\x1b[7m");
    term_text(status);
    term_puts("\x1b[K\x1b[0m");
    move_to((int)(line - ed.top) + 1, (int)(col - ed.left) + 1);
    term_puts("\x1b[?25h");
}

static int load(const char *path)
{
    ed.len = ed.cur = ed.top = ed.left = ed.want = 0;
    ed.dirty = 0;
    ed.msg[0] = '\0';

    plat_info info;
    int r = plat_stat(path, &info);
    if (r == PLAT_ENOENT) {
        /* new file: the directory it goes into must exist */
        if (fs_begin(&ed.writer, path) != PLAT_OK)
            return ed.writer.err;
        fs_abort(&ed.writer);
        snprintf(ed.msg, sizeof ed.msg, "new file");
        return PLAT_OK;
    }
    if (r != PLAT_OK)
        return r;
    int h = plat_open(path, PLAT_READ);
    if (h < 0)
        return h;
    long n;
    while (ed.len < sizeof ed.text &&
           (n = plat_read(h, ed.text + ed.len, sizeof ed.text - ed.len)) != 0) {
        if (n < 0) {
            plat_close(h);
            return (int)n;
        }
        ed.len += (size_t)n;
    }
    plat_close(h);
    return ed.len > EDIT_MAX ? PLAT_ENOSPC : PLAT_OK;
}

static void save(const char *path)
{
    if (fs_begin(&ed.writer, path) == PLAT_OK)
        fs_put(&ed.writer, ed.text, ed.len);
    int r = fs_commit(&ed.writer);
    if (r == PLAT_OK) {
        ed.dirty = 0;
        snprintf(ed.msg, sizeof ed.msg, "saved");
    } else {
        snprintf(ed.msg, sizeof ed.msg, "SAVE FAILED: %s", fs_error(r));
    }
}

static void insert(char c)
{
    if (ed.len >= EDIT_MAX) {
        snprintf(ed.msg, sizeof ed.msg, "file is full (%d bytes)", EDIT_MAX);
        return;
    }
    memmove(ed.text + ed.cur + 1, ed.text + ed.cur, ed.len - ed.cur);
    ed.text[ed.cur++] = c;
    ed.len++;
    ed.dirty = 1;
}

static void erase(size_t at) /* the whole character there */
{
    size_t n = term_next(ed.text, ed.len, at) - at;
    memmove(ed.text + at, ed.text + at + n, ed.len - at - n);
    ed.len -= n;
    ed.dirty = 1;
}

void edit_at(int line)
{
    start_line = line;
}

void edit_run(const char *path, const char *shown_name)
{
    open_ed = plat_lent();
    memset(open_ed, 0, sizeof ed);
    int r = load(path);
    int goto_line = start_line;
    start_line = 0;
    if (r != PLAT_OK) {
        term_puts("edit: ");
        term_text(shown_name);
        term_puts(": ");
        if (r == PLAT_ENOSPC && ed.len > EDIT_MAX)
            term_puts("file is larger than 64 KB, not opened");
        else
            term_puts(fs_error(r));
        term_putc('\n');
        return;
    }

    int quit_asked = 0;
    for (; goto_line > 1 && line_end(ed.cur) < ed.len; goto_line--)
        ed.cur = line_end(ed.cur) + 1;
    term_puts("\x1b[?1049h\x1b[2J");
    for (;;) {
        draw(shown_name);
        int k = term_key();
        if (k == KEY_EOF)
            break;
        if (k == CTRL('q')) {
            if (!ed.dirty || quit_asked)
                break;
            quit_asked = 1;
            snprintf(ed.msg, sizeof ed.msg, "UNSAVED! ^Q again to quit, ^S to save");
            continue;
        }
        quit_asked = 0;
        ed.msg[0] = '\0';

        int vertical = k == KEY_UP || k == KEY_DOWN;
        if (k == CTRL('s')) {
            save(path);
        } else if (k == KEY_LEFT) {
            if (ed.cur > 0) ed.cur = term_back(ed.text, ed.cur);
        } else if (k == KEY_RIGHT) {
            if (ed.cur < ed.len) ed.cur = term_next(ed.text, ed.len, ed.cur);
        } else if (k == KEY_HOME) {
            ed.cur = line_start(ed.cur);
        } else if (k == KEY_END) {
            ed.cur = line_end(ed.cur);
        } else if (k == KEY_UP) {
            size_t start = line_start(ed.cur);
            if (start > 0)
                ed.cur = pos_at_column(line_start(start - 1), ed.want);
        } else if (k == KEY_DOWN) {
            size_t end = line_end(ed.cur);
            if (end < ed.len)
                ed.cur = pos_at_column(end + 1, ed.want);
        } else if (k == KEY_BACKSPACE) {
            if (ed.cur > 0) erase(ed.cur = term_back(ed.text, ed.cur));
        } else if (k == KEY_DELETE) {
            if (ed.cur < ed.len) erase(ed.cur);
        } else if (k == KEY_ENTER) {
            insert('\n');
        } else if (k == '\t') {
            insert('\t');
        } else {
            char typed[3];
            size_t n = term_typed(k, typed);
            if (ed.len + n > EDIT_MAX) /* all of the letter or none */
                insert(typed[0]), n = 0; /* says that the file is full */
            for (size_t i = 0; i < n; i++)
                insert(typed[i]);
        }
        if (!vertical)
            ed.want = column_of(ed.cur);
    }
    term_puts("\x1b[?1049l");
}
