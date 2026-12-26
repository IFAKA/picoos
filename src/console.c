#include <stdio.h>
#include <string.h>

#include "console.h"
#include "font5x7.h"
#include "glyphs.h"
#include "lcd.h"
#include "ui.h"
#include "os.h"

#define INVERSE 0x80
#define LEFT_PX ((LCD_W - CON_COLS * 6) / 2)
#define HISTORY 120 /* lines that left the top, kept to be read again (console_scroll) */

typedef struct {
    int row, col, wrap; /* wrap: the last column was written, next char goes below */
} cursor_t;

typedef struct {
    cursor_t cur;
    int attr, graphics[2], shift;
} saved_t;

enum { TEXT, ESC, CSI, STRING, STRING_ESC, INTER }; /* STRING: a title and the like, swallowed */
#define PARAMS 16

static struct {
    /* one byte per cell: ASCII, plus INVERSE */
    char cells[CON_ROWS][CON_COLS], main[CON_ROWS][CON_COLS], shown[CON_ROWS][CON_COLS];
    cursor_t cur;
    saved_t saved, main_saved; /* ESC 7, and what 1049 keeps */
    int attr, visible;
    int esc, mark, inter, nparam, sub;  /* mark: ? or > after ESC [; sub: after a ':' */
    uint16_t param[PARAMS];
    int top, bottom;           /* the lines that scroll */
    int raw_lf;                /* a remote shell: '\n' only goes down, and questions are answered */
    int insert, no_wrap, app_keys, other; /* other: the second screen is up */
    int shift, graphics[2];    /* the VT100 line-drawing set */
    unsigned char last;        /* what CSI b repeats */
    unsigned utf;              /* the character being put together */
    int utf_more;              /* bytes it still needs */
    char reply[64];            /* answers to the server, until ssh takes them */
    int nreply;
    char banner[CON_COLS + 1], status[16];
    char old[HISTORY][CON_COLS]; /* a ring; old_next: where the next line goes */
    int old_next, old_count;
    int back;                    /* how many lines up the screen shows; 0: the present */
    int held;
} con;

static void clear(int row, int from, int n)
{
    memset(con.cells[row] + from, ' ', (size_t)n);
}

static void clear_all(void)
{
    memset(con.cells, ' ', sizeof con.cells);
}

static void draw_cell(int row, int col, unsigned char v)
{
    uint8_t px[6 * 8 * 2];
    int code = v & 127;
    const uint8_t *glyph = code < 32 ? font_extra[code - 1] : font5x7[code - 32];
    int joins = code > GLYPH_LETTERS && code <= GLYPH_LETTERS + 13; /* lines, block and shade fill the gap */
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 6; x++) {
            int ink = (x < 5 || joins) && (glyph[x < 5 ? x : 3] >> y & 1);
            if (v & INVERSE)
                ink = !ink;
            px[(y * 6 + x) * 2] = (ink ? UI_INK : UI_PAPER) >> 8;
            px[(y * 6 + x) * 2 + 1] = (ink ? UI_INK : UI_PAPER) & 0xFF;
        }
    }
    lcd_blit(LEFT_PX + col * 6, row * 8, 6, 8, px);
}

/* what stands on a row of the screen: scrolled back, the upper rows are old lines */
static const char *seen(int r)
{
    if (r >= con.back)
        return con.cells[r - con.back];
    return con.old[(con.old_next - con.back + r + HISTORY) % HISTORY];
}

static void flush(void)
{
    if (con.held)
        return;
    char scrolled[24];
    const char *corner = con.status;
    if (con.back) {
        snprintf(scrolled, sizeof scrolled, " back %d ", con.back);
        corner = scrolled;
    }
    int status = CON_COLS - (int)strlen(corner); /* its first column */
    for (int r = 0; r < CON_ROWS; r++) {
        const char *row = seen(r);
        for (int c = 0; c < CON_COLS; c++) {
            char v = row[c];
            if (!con.back && con.visible && r == con.cur.row && c == con.cur.col)
                v = (char)(v ^ INVERSE);
            if (r == 0 && c >= status)
                v = (char)(corner[c - status] | INVERSE);
            if (r == 0 && con.banner[0]) {
                size_t len = strlen(con.banner);
                v = (char)((c < (int)len ? con.banner[c] : ' ') | INVERSE);
            }
            if (v != con.shown[r][c]) {
                con.shown[r][c] = v;
                draw_cell(r, c, (unsigned char)v);
            }
        }
    }
}

static int clamp(int v, int low, int high)
{
    return v < low ? low : v > high ? high : v;
}

/* the lines from..to move up n (down when n < 0), the new ones are empty */
static void scroll(int from, int to, int n)
{
    int lines = to - from + 1, gap = n < 0 ? -n : n;
    if (lines <= 0 || !gap)
        return;
    if (gap > lines)
        gap = lines;
    size_t kept = (size_t)(lines - gap) * CON_COLS;
    memmove(con.cells[from + (n > 0 ? 0 : gap)], con.cells[from + (n > 0 ? gap : 0)], kept);
    for (int i = 0; i < gap; i++)
        clear(n > 0 ? to - i : from + i, 0, CON_COLS);
}

/* the n top lines are about to leave the screen */
static void keep(int n)
{
    if (con.other || con.top)
        return; /* a full-screen program, or lines under a header that stays */
    for (int r = 0; r < n && r <= con.bottom; r++) {
        memcpy(con.old[con.old_next], con.cells[r], CON_COLS);
        con.old_next = (con.old_next + 1) % HISTORY;
        if (con.old_count < HISTORY)
            con.old_count++;
    }
}

static void line_feed(void)
{
    con.cur.wrap = 0;
    if (con.cur.row == con.bottom) {
        keep(1);
        scroll(con.top, con.bottom, 1);
    }
    else if (con.cur.row < CON_ROWS - 1)
        con.cur.row++;
}

static void reverse_feed(void)
{
    con.cur.wrap = 0;
    if (con.cur.row == con.top)
        scroll(con.top, con.bottom, -1);
    else if (con.cur.row > 0)
        con.cur.row--;
}

/* to a column; up or down it stops at the edge of the scrolling lines it starts in */
static void move_to(int row, int col)
{
    con.cur.row = clamp(row, 0, CON_ROWS - 1);
    con.cur.col = clamp(col, 0, CON_COLS - 1);
    con.cur.wrap = 0;
}

static void move_lines(int n)
{
    int row = con.cur.row, to = row + n;
    if (row >= con.top && to < con.top)
        to = con.top;
    if (row <= con.bottom && to > con.bottom)
        to = con.bottom;
    move_to(to, con.cur.col);
}

/* n cells appear (n > 0) or go (n < 0) at the cursor, the rest of the line moves */
static void shift_line(int n)
{
    char *at = con.cells[con.cur.row] + con.cur.col;
    int left = CON_COLS - con.cur.col, gap = clamp(n < 0 ? -n : n, 0, left);
    if (n > 0) {
        memmove(at + gap, at, (size_t)(left - gap));
        clear(con.cur.row, con.cur.col, gap);
    } else {
        memmove(at, at + gap, (size_t)(left - gap));
        clear(con.cur.row, CON_COLS - gap, gap);
    }
    con.cur.wrap = 0;
}

static void whole_screen_scrolls(void)
{
    con.top = 0;
    con.bottom = CON_ROWS - 1;
}

/* code: what a cell holds, without INVERSE */
static void put_cell(unsigned char code)
{
    if (con.cur.wrap) {
        con.cur.col = 0;
        line_feed();
    }
    if (con.insert)
        shift_line(1);
    con.cells[con.cur.row][con.cur.col] = (char)(code | con.attr);
    if (con.cur.col < CON_COLS - 1)
        con.cur.col++;
    else
        con.cur.wrap = !con.no_wrap;
}

static void put_char(unsigned char c)
{
    con.last = c < 127 ? c : '?';
    put_cell(con.last);
}

static void save(saved_t *to)
{
    to->cur = con.cur;
    to->attr = con.attr;
    to->shift = con.shift;
    memcpy(to->graphics, con.graphics, sizeof con.graphics);
}

static void restore(const saved_t *from)
{
    con.cur = from->cur;
    con.attr = from->attr;
    con.shift = from->shift;
    memcpy(con.graphics, from->graphics, sizeof con.graphics);
}

static void answer(const char *s)
{
    size_t n = strlen(s);
    if (con.raw_lf && (size_t)con.nreply + n <= sizeof con.reply) {
        memcpy(con.reply + con.nreply, s, n);
        con.nreply += (int)n;
    }
}

static void other_screen(int on)
{
    if (on == con.other)
        return; /* leaving a screen that was never entered would show nothing */
    con.other = on;
    if (on)
        memcpy(con.main, con.cells, sizeof con.cells);
    else
        memcpy(con.cells, con.main, sizeof con.cells);
}

/* everything a program may have left on */
static void reset_modes(void)
{
    con.attr = con.shift = con.graphics[0] = con.graphics[1] = 0;
    con.insert = con.no_wrap = con.app_keys = con.cur.wrap = 0;
    con.visible = 1;
    whole_screen_scrolls();
    save(&con.saved);
    con.saved.cur = (cursor_t){ 0 };
}

static void private_mode(int a, int on)
{
    switch (a) {
    case 1: con.app_keys = on; break;
    case 7:
        con.no_wrap = !on;
        con.cur.wrap = 0;
        break;
    case 25: con.visible = on; break;
    case 47:
    case 1047:
        if (!on && con.other && a == 1047)
            clear_all();
        other_screen(on);
        break;
    case 1049:
        if (on && !con.other) {
            save(&con.main_saved);
            other_screen(1);
            clear_all();
        } else if (!on && con.other) {
            other_screen(0);
            restore(&con.main_saved);
            con.visible = 1;
        }
        break;
    case 7701: /* ours: ssh says a remote shell starts or ended */
        con.raw_lf = on;
        con.nreply = 0;
        break;
    }
}

/* one attribute: inverse. Colours and the rest are read past */
static void rendition(void)
{
    for (int i = 0; i <= con.nparam && i < PARAMS; i++) {
        int p = con.param[i];
        if (p == 0 || p == 27) {
            con.attr = 0;
        } else if (p == 7) {
            con.attr = INVERSE;
        } else if ((p == 38 || p == 48 || p == 58) && i + 1 < PARAMS && i < con.nparam) {
            i += con.param[i + 1] == 5 ? 2 : con.param[i + 1] == 2 ? 4 : 0; /* 5;n and 2;r;g;b */
        }
    }
}

static void erase_screen(int how)
{
    if (how == 2) {
        clear_all();
    } else if (how == 0) { /* from the cursor to the end */
        clear(con.cur.row, con.cur.col, CON_COLS - con.cur.col);
        for (int r = con.cur.row + 1; r < CON_ROWS; r++)
            clear(r, 0, CON_COLS);
    } else if (how == 1) {
        for (int r = 0; r < con.cur.row; r++)
            clear(r, 0, CON_COLS);
        clear(con.cur.row, 0, con.cur.col + 1);
    } else if (how == 3) {
        con.old_count = con.back = 0;
    }
}

static void csi(char final)
{
    int a = con.param[0], b = con.param[1];
    int n = a > 0 ? a : 1;
    if (con.inter)
        return; /* none of those is known */
    if (con.mark) {
        if (con.mark == '?' && (final == 'h' || final == 'l'))
            for (int i = 0; i <= con.nparam && i < PARAMS; i++)
                private_mode(con.param[i], final == 'h');
        else if (con.mark == '>' && final == 'c' && !a)
            answer("\x1b[>1;10;0c");
        return;
    }
    switch (final) {
    case 'A': move_lines(-n); break;
    case 'B':
    case 'e': move_lines(n); break;
    case 'C':
    case 'a': move_to(con.cur.row, con.cur.col + n); break;
    case 'D': move_to(con.cur.row, con.cur.col - n); break;
    case 'E':
        move_lines(n);
        con.cur.col = 0;
        break;
    case 'F':
        move_lines(-n);
        con.cur.col = 0;
        break;
    case 'G':
    case '`': move_to(con.cur.row, n - 1); break;
    case 'd': move_to(n - 1, con.cur.col); break;
    case 'H':
    case 'f': move_to(n - 1, b - 1); break;
    case 'I': move_to(con.cur.row, (con.cur.col / 8 + clamp(n, 1, 8)) * 8); break;
    case 'Z': move_to(con.cur.row, ((con.cur.col + 7) / 8 - clamp(n, 1, 8)) * 8); break;
    case 'K': /* with a pending wrap the line is exactly full: keep its last character */
        if (a == 2)
            clear(con.cur.row, 0, CON_COLS);
        else if (a == 1)
            clear(con.cur.row, 0, con.cur.col + 1);
        else if (a == 0 && !con.cur.wrap)
            clear(con.cur.row, con.cur.col, CON_COLS - con.cur.col);
        break;
    case 'J': erase_screen(a); break;
    case 'L':
    case 'M':
        if (con.cur.row >= con.top && con.cur.row <= con.bottom) {
            scroll(con.cur.row, con.bottom, final == 'M' ? n : -n);
            con.cur.col = con.cur.wrap = 0;
        }
        break;
    case 'S':
        keep(n);
        scroll(con.top, con.bottom, n);
        break;
    case 'T': scroll(con.top, con.bottom, -n); break;
    case '@': shift_line(n); break;
    case 'P': shift_line(-n); break;
    case 'X':
        clear(con.cur.row, con.cur.col, clamp(n, 0, CON_COLS - con.cur.col));
        con.cur.wrap = 0;
        break;
    case 'b':
        for (int i = clamp(n, 0, CON_ROWS * CON_COLS); i && con.last; i--)
            put_cell(con.last);
        break;
    case 'r': {
        int top = n - 1, bottom = b > 0 && b <= CON_ROWS ? b - 1 : CON_ROWS - 1;
        whole_screen_scrolls();
        if (top < bottom) {
            con.top = top;
            con.bottom = bottom;
        }
        move_to(0, 0);
        break;
    }
    case 's': save(&con.saved); break;
    case 'u': restore(&con.saved); break;
    case 'h':
    case 'l':
        if (a == 4)
            con.insert = final == 'h';
        break;
    case 'm': rendition(); break;
    case 'n':
        if (a == 5) {
            answer("\x1b[0n");
        } else if (a == 6) {
            char at[16];
            snprintf(at, sizeof at, "\x1b[%d;%dR", con.cur.row + 1, con.cur.col + 1);
            answer(at);
        }
        break;
    case 'c':
        if (!a)
            answer("\x1b[?62;1;6c"); /* a VT220 */
        break;
    }
}

/* the character after ESC */
static void escape(unsigned char c)
{
    switch (c) {
    case '[':
        con.esc = CSI;
        con.mark = con.inter = con.nparam = con.sub = 0;
        memset(con.param, 0, sizeof con.param);
        break;
    case ']': case 'P': case '_': case '^': case 'X': case 'k': con.esc = STRING; break;
    case 'M': reverse_feed(); break;
    case 'D': line_feed(); break;
    case 'E':
        line_feed();
        con.cur.col = 0;
        break;
    case '7': save(&con.saved); break;
    case '8': restore(&con.saved); break;
    case 'Z': answer("\x1b[?62;1;6c"); break;
    case 'c':
        other_screen(0);
        reset_modes();
        clear_all();
        con.cur = (cursor_t){ 0 };
        break;
    }
}

static void control(unsigned char c)
{
    if (c == 14 || c == 15) {
        con.shift = c == 14;
    } else if (c == '\b') { /* our own line editor rubs out the last column too; a server means one to the left */
        if (con.cur.col > 0 && (!con.cur.wrap || con.raw_lf))
            con.cur.col--;
        con.cur.wrap = 0;
    } else if (c == '\r') {
        con.cur.col = con.cur.wrap = 0;
    } else if (c == '\n' || c == 11 || c == 12) { /* like a tty with onlcr */
        if (!con.raw_lf)
            con.cur.col = 0;
        line_feed();
    } else if (c == '\t') {
        move_to(con.cur.row, (con.cur.col / 8 + 1) * 8);
    }
}

static void sequence(unsigned char c)
{
    if (c >= '0' && c <= '9') {
        if (!con.sub && con.nparam < PARAMS && con.param[con.nparam] < 1000)
            con.param[con.nparam] = (uint16_t)(con.param[con.nparam] * 10 + c - '0');
    } else if (c == ';') {
        if (con.nparam < PARAMS)
            con.nparam++;
        con.sub = 0;
    } else if (c == ':') {
        con.sub = 1;
    } else if (c >= '<' && c <= '?') {
        con.mark = c;
    } else if (c >= 0x20 && c < 0x30) {
        con.inter = c;
    } else if (c >= 0x40 && c < 0x7F) {
        con.esc = TEXT;
        csi((char)c);
    }
}

/* the VT100 line letters, and what each looks like here */
static const char dec_letters[] = "`ajklmnopqrstuvwx~";
static const unsigned char dec_codes[] = { 24, 23, 16, 14, 13, 15, 21, 11, 11, 11, 11, 11, 17, 18, 20, 19, 12, 24 };
_Static_assert(sizeof dec_codes == sizeof dec_letters - 1, "a code for each letter");
_Static_assert(sizeof font_extra / sizeof font_extra[0] == sizeof glyph_unicode / sizeof glyph_unicode[0],
               "a picture for each glyph");

static int dec_code(unsigned char c) /* 0: not a line letter */
{
    const char *p = c ? strchr(dec_letters, c) : NULL;
    return p ? dec_codes[p - dec_letters] : 0;
}

/* heavy, double, dashed and rounded lines (U+2500..) as their plain one */
static int box_code(unsigned u)
{
    static const char like[] = "qqxxqqxxqqxxllllkkkkmmmmjjjjttttttttuuuuuuuuwwwwwwwwvvvvvvvvnnnn"
                               "nnnnnnnnnnnnqqxxqxlllkkkmmmjjjtttuuuwwwvvvnnnlkjm/\\Xqxqxqxqxqxqx";
    _Static_assert(sizeof like == 129, "U+2500..U+257F");
    char c = like[u - 0x2500];
    int code = dec_code((unsigned char)c);
    return code ? code : c;
}

/* cells the server moves its cursor by: 0, 1 or 2 */
static int width(unsigned u)
{
    static const uint16_t wide[][2] = {
        { 0x1100, 0x115F }, { 0x231A, 0x231B }, { 0x23E9, 0x23EC }, { 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 },
        { 0x25FD, 0x25FE }, { 0x2614, 0x2615 }, { 0x2648, 0x2653 }, { 0x267F, 0x267F }, { 0x2693, 0x2693 },
        { 0x26A1, 0x26A1 }, { 0x26AA, 0x26AB }, { 0x26BD, 0x26BE }, { 0x26C4, 0x26C5 }, { 0x26CE, 0x26CE },
        { 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA }, { 0x26F2, 0x26F5 }, { 0x26FA, 0x26FA }, { 0x26FD, 0x26FD },
        { 0x2705, 0x2705 }, { 0x270A, 0x270B }, { 0x2728, 0x2728 }, { 0x274C, 0x274C }, { 0x274E, 0x274E },
        { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF },
        { 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 }, { 0x2E80, 0x303E }, { 0x3041, 0xA4CF },
        { 0xAC00, 0xD7A3 }, { 0xF900, 0xFAFF }, { 0xFE30, 0xFE4F }, { 0xFF00, 0xFF60 }, { 0xFFE0, 0xFFE6 },
    };
    if ((u >= 0x300 && u <= 0x36F) || (u >= 0x20D0 && u <= 0x20FF) || (u >= 0x200B && u <= 0x200F) ||
        (u >= 0xFE00 && u <= 0xFE0F) || (u >= 0xFE20 && u <= 0xFE2F) || u == 0xAD || u == 0xFEFF ||
        (u >= 0xE0000 && u <= 0xE01EF))
        return 0; /* marks that sit on the letter before */
    if ((u >= 0x1F300 && u <= 0x1F64F) || (u >= 0x1F680 && u <= 0x1F6FF) || (u >= 0x1F900 && u <= 0x1F9FF) ||
        (u >= 0x1FA70 && u <= 0x1FAFF) || (u >= 0x20000 && u <= 0x3FFFD))
        return 2;
    for (size_t i = 0; i < sizeof wide / sizeof wide[0]; i++)
        if (u >= wide[i][0] && u <= wide[i][1])
            return 2;
    return 1;
}

/* the cell for a character past ASCII that takes one column */
static unsigned char cell_for(unsigned u)
{
    int code = glyph_code(u);
    if (code)
        return (unsigned char)code;
    if (u >= 0x2500 && u <= 0x257F)
        return (unsigned char)box_code(u);
    if (u >= 0x2580 && u <= 0x259F) /* blocks and shades */
        return (unsigned char)glyph_code(u >= 0x2591 && u <= 0x2593 ? 0x2591 : 0x2588);
    if (u == 0x2022 || u == 0x2219 || u == 0x25CF || u == 0x23FA)
        return (unsigned char)glyph_code(0xB7);
    if (u == 0x23BF)
        return (unsigned char)glyph_code(0x2514);
    if (u == 0x276F || u == 0x25B6 || u == 0x25B8)
        return '>';
    if (u == 0x2713 || u == 0x2714)
        return 'v';
    if (u == 0x2717 || u == 0x2718)
        return 'x';
    if ((u >= 0x2722 && u <= 0x274B) || (u >= 0x2800 && u <= 0x28FF)) /* spinners */
        return '*';
    char near = term_ascii(u)[0];
    return near ? (unsigned char)near : '?';
}

static void show(unsigned u)
{
    int n = width(u);
    if (n == 1) {
        put_char(cell_for(u));
    } else if (n == 2) {
        if (con.cur.col == CON_COLS - 1 && !con.cur.wrap && !con.no_wrap)
            put_cell((unsigned char)' '); /* it does not fit: it goes whole to the next line */
        put_char('?');
        put_char(' ');
    }
}

static void text(unsigned char c)
{
    if (con.utf_more && (c & 0xC0) == 0x80) {
        con.utf = con.utf << 6 | (c & 63u);
        if (!--con.utf_more)
            show(con.utf);
        return;
    }
    if (con.utf_more) {
        con.utf_more = 0;
        put_char('?'); /* a character cut short */
    }
    if (c >= 0xC0 && c < 0xF8) {
        con.utf_more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
        con.utf = c & (0x3Fu >> con.utf_more);
    } else if (c >= 0x80) {
        put_char('?');
    } else {
        int line = con.graphics[con.shift] ? dec_code(c) : 0;
        put_char(line ? (unsigned char)line : c);
    }
}

static void feed(unsigned char c)
{
    if (con.esc == STRING) { /* ends with BEL or ESC \ */
        con.esc = c == 7 || c == 24 || c == 26 ? TEXT : c == 27 ? STRING_ESC : STRING;
        return;
    }
    if (con.esc == STRING_ESC) {
        con.esc = c == '\\' ? TEXT : ESC;
        con.inter = 0;
        if (c == '\\')
            return;
    }
    if (c < 32 || c == 127) { /* control bytes work inside a sequence too */
        if (c == 27) {
            con.esc = ESC;
            con.inter = 0;
        } else if (c == 24 || c == 26) {
            con.esc = TEXT;
        } else {
            control(c);
        }
        return;
    }
    switch (con.esc) {
    case ESC:
        if (c < 0x30) {
            con.inter = c;
            con.esc = INTER;
        } else {
            con.esc = TEXT;
            escape(c);
        }
        break;
    case INTER:
        if (c >= 0x30) {
            if (con.inter == '(' || con.inter == ')')
                con.graphics[con.inter == ')'] = c == '0';
            con.esc = TEXT;
        }
        break;
    case CSI: sequence(c); break;
    default: text(c);
    }
}

int console_reply(char *out, int max)
{
    int n = con.nreply < max ? con.nreply : max;
    memcpy(out, con.reply, (size_t)n);
    con.nreply -= n;
    memmove(con.reply, con.reply + n, (size_t)con.nreply);
    return n;
}

int console_app_keys(void)
{
    return con.app_keys;
}

int console_row(int row, char *out, int max)
{
    int n = max < CON_COLS ? max : CON_COLS;
    if (row < 0 || row >= CON_ROWS)
        return 0;
    memcpy(out, seen(row), (size_t)n);
    return n;
}

int console_scroll(int pages)
{
    if (con.other)
        return 0;
    int to = pages ? clamp(con.back + pages * (CON_ROWS / 2), 0, con.old_count) : 0;
    if (to != con.back) {
        con.back = to;
        flush();
    }
    return 1;
}

void console_write(const char *s, size_t n)
{
    if (n)
        con.back = 0; /* something new: the present is shown */
    for (size_t i = 0; i < n; i++)
        feed((unsigned char)s[i]);
    flush();
}

void console_banner(const char *text)
{
    size_t n = 0, len = text ? strlen(text) : 0;
    for (size_t at = 0; at < len && n < CON_COLS; at = term_next(text, len, at)) {
        const char *c = term_cell(text + at, term_next(text, len, at) - at);
        int code = c[1] ? glyph_code((((unsigned char)c[0] & 31u) << 6) | (c[1] & 63u)) : (unsigned char)c[0];
        con.banner[n++] = (char)(code ? code : '?');
    }
    con.banner[n] = '\0';
    flush();
}

void console_status(const char *text)
{
    size_t n = 0;
    for (; text && text[n] && n + 1 < sizeof con.status; n++)
        con.status[n] = text[n];
    con.status[n] = '\0';
    flush();
}

void console_init(void)
{
    memset(&con, 0, sizeof con);
    reset_modes();
    clear_all();
    memcpy(con.shown, con.cells, sizeof con.shown); /* lcd_init left it black */
    lcd_init();
    flush();
}

void console_hold(int on)
{
    con.held = on;
    if (!on)
        console_redraw();
}

void console_redraw(void)
{
    memset(con.shown, 0, sizeof con.shown); /* no cell holds 0: all are sent again */
    static const uint8_t edge[LEFT_PX * 8 * 2]; /* paper: the columns beside the cells, which an app may have drawn on */
    for (int y = 0; y < LCD_H; y += 8) {
        lcd_blit(0, y, LEFT_PX, 8, edge);
        lcd_blit(LCD_W - LEFT_PX, y, LEFT_PX, 8, edge);
    }
    flush();
}
