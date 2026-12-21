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
    int esc, private, nparam, param[2]; /* esc: 0 text, 1 after ESC, 2 in CSI */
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
    for (int r = 0; r < CON_ROWS; r++) {
        for (int c = 0; c < CON_COLS; c++) {
            char v = con.cells[r][c];
            if (con.visible && r == con.cur.row && c == con.cur.col)
                v = (char)(v ^ INVERSE);
            if (v != con.shown[r][c]) {
                con.shown[r][c] = v;
                draw_cell(r, c, (unsigned char)v);
            }
        }
    }
}

static void line_feed(void)
{
    if (con.cur.row < CON_ROWS - 1) {
        con.cur.row++;
    } else {
        memmove(con.cells[0], con.cells[1], sizeof con.cells - sizeof con.cells[0]);
        clear(CON_ROWS - 1, 0, CON_COLS);
    }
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
        if (a == 25) {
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
        if (!con.cur.wrap)
            clear(con.cur.row, con.cur.col, CON_COLS - con.cur.col);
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
        if (a == 2)
            clear_all();
        break;
    case 'm':
        con.attr = a == 7 ? INVERSE : 0;
        break;
    }
}

static void feed(unsigned char c)
{
    if (con.esc == 1) {
        con.esc = c == '[' ? 2 : 0;
        con.private = con.nparam = con.param[0] = con.param[1] = 0;
    } else if (con.esc == 2) {
        if (c == '?') {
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
    } else if (c == 27) {
        con.esc = 1;
    } else if (c == '\r') {
        con.cur.col = con.cur.wrap = 0;
    } else if (c == '\n') { /* like a tty with onlcr */
        con.cur.col = con.cur.wrap = 0;
        line_feed();
    } else if (c == '\t') {
        int col = (con.cur.col / 8 + 1) * 8;
        con.cur.col = col < CON_COLS ? col : CON_COLS - 1;
    } else if (c >= 32) {
        put_char(c);
    }
}

void console_write(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        feed((unsigned char)s[i]);
    flush();
}

void console_init(void)
{
    memset(&con, 0, sizeof con);
    clear_all();
    memcpy(con.shown, con.cells, sizeof con.shown); /* lcd_init left it black */
    con.visible = 1;
    lcd_init();
    flush();
}

void console_redraw(void)
{
    memset(con.shown, 0, sizeof con.shown); /* no cell holds 0: all are sent again */
    flush();
}
