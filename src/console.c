#include <string.h>

#include "console.h"
#include "font5x7.h"
#include "lcd.h"

#define INVERSE 0x80
#define LEFT_PX ((LCD_W - CON_COLS * 6) / 2)

typedef struct {
    int row, col, wrap; /* wrap: the last column was written, next char goes below */
} cursor_t;

static struct {
    /* one byte per cell: ASCII, plus INVERSE */
    char cells[CON_ROWS][CON_COLS], main[CON_ROWS][CON_COLS], shown[CON_ROWS][CON_COLS];
    cursor_t cur, main_cur;
    int attr, visible;
    int esc, private, nparam, param[2]; /* esc: 0 text, 1 after ESC, 2 in CSI, 3 in OSC, 4 skip one, 5/6 charset G0/G1 */
    int top, bottom;           /* the lines that scroll */
    int raw_lf;                /* a remote shell: '\n' only goes down */
    int shift, graphics[2];    /* the VT100 line-drawing set */
    cursor_t saved;
    char banner[CON_COLS + 1], status[16];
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
    const uint8_t *glyph = font5x7[(v & 127) - 32];
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 6; x++) {
            int ink = x < 5 && (glyph[x] >> y & 1);
            if (v & INVERSE)
                ink = !ink;
            px[(y * 6 + x) * 2] = px[(y * 6 + x) * 2 + 1] = ink ? 0xFF : 0x00;
        }
    }
    lcd_blit(LEFT_PX + col * 6, row * 8, 6, 8, px);
}

static void flush(void)
{
    if (con.held)
        return;
    int status = CON_COLS - (int)strlen(con.status); /* its first column */
    for (int r = 0; r < CON_ROWS; r++) {
        for (int c = 0; c < CON_COLS; c++) {
            char v = con.cells[r][c];
            if (con.visible && r == con.cur.row && c == con.cur.col)
                v = (char)(v ^ INVERSE);
            if (r == 0 && c >= status)
                v = (char)(con.status[c - status] | INVERSE);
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

static void line_feed(void)
{
    if (con.cur.row == con.bottom) {
        memmove(con.cells[con.top], con.cells[con.top + 1], (size_t)(con.bottom - con.top) * CON_COLS);
        clear(con.bottom, 0, CON_COLS);
    } else if (con.cur.row < CON_ROWS - 1) {
        con.cur.row++;
    }
}

static void reverse_feed(void)
{
    if (con.cur.row == con.top) {
        memmove(con.cells[con.top + 1], con.cells[con.top], (size_t)(con.bottom - con.top) * CON_COLS);
        clear(con.top, 0, CON_COLS);
    } else if (con.cur.row > 0) {
        con.cur.row--;
    }
}

static void whole_screen_scrolls(void)
{
    con.top = 0;
    con.bottom = CON_ROWS - 1;
}

static void put_char(unsigned char c)
{
    if (con.cur.wrap) {
        con.cur.col = 0;
        con.cur.wrap = 0;
        line_feed();
    }
    con.cells[con.cur.row][con.cur.col] = (char)((c < 127 ? c : '?') | con.attr);
    if (con.cur.col < CON_COLS - 1)
        con.cur.col++;
    else
        con.cur.wrap = 1;
}

static void csi(char final)
{
    int a = con.param[0], b = con.param[1];
    if (con.private) {
        int on = final == 'h';
        if (final != 'h' && final != 'l')
            return;
        if (a == 7701) {
            con.raw_lf = on;
        } else if (a == 25) {
            con.visible = on;
        } else if (a == 1049) {
            if (on) {
                memcpy(con.main, con.cells, sizeof con.cells);
                con.main_cur = con.cur;
                clear_all();
            } else {
                memcpy(con.cells, con.main, sizeof con.cells);
                con.cur = con.main_cur;
                con.attr = 0;
                con.visible = 1;
            }
        }
        return;
    }
    switch (final) {
    case 'K': /* with a pending wrap the line is exactly full: keep its last character */
        if (a == 2)
            clear(con.cur.row, 0, CON_COLS);
        else if (a == 1)
            clear(con.cur.row, 0, con.cur.col + 1);
        else if (!con.cur.wrap)
            clear(con.cur.row, con.cur.col, CON_COLS - con.cur.col);
        break;
    case 'A':
        con.cur.row -= a > 0 ? a : 1;
        if (con.cur.row < 0)
            con.cur.row = 0;
        con.cur.wrap = 0;
        break;
    case 'B':
        con.cur.row += a > 0 ? a : 1;
        if (con.cur.row >= CON_ROWS)
            con.cur.row = CON_ROWS - 1;
        con.cur.wrap = 0;
        break;
    case 'D':
        con.cur.col -= a > 0 ? a : 1;
        if (con.cur.col < 0)
            con.cur.col = 0;
        con.cur.wrap = 0;
        break;
    case 'C':
        con.cur.col += a > 0 ? a : 1;
        if (con.cur.col >= CON_COLS)
            con.cur.col = CON_COLS - 1;
        con.cur.wrap = 0;
        break;
    case 'H':
        con.cur.row = a > CON_ROWS ? CON_ROWS - 1 : a > 0 ? a - 1 : 0;
        con.cur.col = b > CON_COLS ? CON_COLS - 1 : b > 0 ? b - 1 : 0;
        con.cur.wrap = 0;
        break;
    case 'J': /* 2: the screen; 3: scrollback, which there is none of */
        if (a == 2) {
            clear_all();
        } else if (a == 0) { /* from the cursor to the end */
            clear(con.cur.row, con.cur.col, CON_COLS - con.cur.col);
            for (int r = con.cur.row + 1; r < CON_ROWS; r++)
                clear(r, 0, CON_COLS);
        }
        break;
    case 'r':
        whole_screen_scrolls();
        if (a > 0)
            con.top = a - 1;
        if (b > 0 && b <= CON_ROWS)
            con.bottom = b - 1;
        if (con.top >= con.bottom)
            whole_screen_scrolls();
        con.cur.row = con.cur.col = con.cur.wrap = 0;
        break;
    case 'm':
        con.attr = a == 7 ? INVERSE : 0;
        break;
    }
}

static void feed(unsigned char c)
{
    if (con.esc == 1) {
        con.esc = c == '[' ? 2 : c == ']' ? 3 : c == '(' ? 5 : c == ')' ? 6 : 0;
        if (c == 'M')
            reverse_feed();
        else if (c == 'D' || c == 'E')
            line_feed();
        else if (c == '7')
            con.saved = con.cur;
        else if (c == '8')
            con.cur = con.saved;
        if (c == 'E')
            con.cur.col = con.cur.wrap = 0;
        con.private = con.nparam = con.param[0] = con.param[1] = 0;
    } else if (con.esc == 2) {
        if (c == '?' || c == '>' || c == '=') {
            con.private = 1;
        } else if (c >= '0' && c <= '9') {
            if (con.nparam < 2 && con.param[con.nparam] < 10000)
                con.param[con.nparam] = con.param[con.nparam] * 10 + c - '0';
        } else if (c == ';') {
            con.nparam++;
        } else {
            con.esc = 0;
            csi((char)c);
        }
    } else if (con.esc == 3) { /* a window title: ends with BEL or ESC \\ */
        con.esc = c == 7 ? 0 : c == 27 ? 4 : 3;
    } else if (con.esc == 4) {
        con.esc = 0;
    } else if (con.esc >= 5) {
        con.graphics[con.esc - 5] = c == '0';
        con.esc = 0;
    } else if (c == 14 || c == 15) {
        con.shift = c == 14;
    } else if (c == 27) {
        con.esc = 1;
    } else if (c == '\b') {
        if (con.cur.col > 0 && !con.cur.wrap)
            con.cur.col--;
        con.cur.wrap = 0;
    } else if (c == '\r') {
        con.cur.col = con.cur.wrap = 0;
    } else if (c == '\n') { /* like a tty with onlcr */
        if (!con.raw_lf)
            con.cur.col = 0;
        con.cur.wrap = 0;
        line_feed();
    } else if (c == '\t') {
        int col = (con.cur.col / 8 + 1) * 8;
        con.cur.col = col < CON_COLS ? col : CON_COLS - 1;
    } else if (c >= 32 && (c & 0xC0) != 0x80) { /* one mark per UTF-8 character */
        if (con.graphics[con.shift] && c >= 'j' && c <= 'x')
            c = c == 'q' ? '-' : c == 'x' ? '|' : '+';
        put_char(c);
    }
}

int console_row(int row, char *out, int max)
{
    int n = max < CON_COLS ? max : CON_COLS;
    if (row < 0 || row >= CON_ROWS)
        return 0;
    memcpy(out, con.cells[row], (size_t)n);
    return n;
}

void console_write(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        feed((unsigned char)s[i]);
    flush();
}

void console_banner(const char *text)
{
    size_t n = 0;
    for (; text && text[n] && n < CON_COLS; n++)
        con.banner[n] = text[n] >= 32 && text[n] < 127 ? text[n] : '?';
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
    whole_screen_scrolls();
    clear_all();
    memcpy(con.shown, con.cells, sizeof con.shown); /* lcd_init left it black */
    con.visible = 1;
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
    flush();
}
