#include <string.h>

#include "glyphs.h"
#include "os.h"

static char out[1024];
static size_t used;
static term_sink *piped, *base; /* a pipe or > of the shell; what `ask` reads instead of the screen */
static int erring, failed;

void term_raw(const char *s, size_t n)
{
    if (base)
        base(s, n);
    else
        plat_write(s, n);
}

void term_flush(void)
{
    size_t n = used;
    used = 0;
    if (n)
        (piped && !erring ? piped : term_raw)(out, n);
}

void term_pipe(term_sink *to)
{
    term_flush();
    piped = to;
}

void term_capture(term_sink *to)
{
    term_flush();
    base = to;
}

int term_captured(void)
{
    return base ? 2 : piped != NULL;
}

void term_error(int on)
{
    term_flush();
    erring = on;
    failed |= on;
}

int term_failed(void)
{
    int was = failed;
    failed = 0;
    return was;
}

void term_put(const char *s, size_t n)
{
    while (n > 0) {
        if (used == sizeof out)
            term_flush();
        size_t room = sizeof out - used;
        size_t k = n < room ? n : room;
        memcpy(out + used, s, k);
        used += k;
        s += k;
        n -= k;
    }
}

void term_puts(const char *s)
{
    term_put(s, strlen(s));
}

void term_putc(char c)
{
    term_put(&c, 1);
}

const char *term_ascii(unsigned u)
{
    static const char latin[] = /* U+00C0..U+00FF */
        "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    static char one[4];
    int code = glyph_code(u);
    if (code && code <= GLYPH_LETTERS) {
        one[glyph_utf8(u, one)] = '\0';
        return one;
    }
    one[1] = '\0';
    if ((u >= 0xC0 && u <= 0xFF) || (u >= 32 && u < 127)) {
        one[0] = u < 127 ? (char)u : latin[u - 0xC0];
        return one;
    }
    switch (u) {
    case 0xA0: return " ";
    case 0x2018: case 0x2019: return "'";
    case 0x201C: case 0x201D: case 0xAB: case 0xBB: return "\"";
    case 0x2013: case 0x2014: case 0x2212: return "-";
    case 0x2022: case 0xB7: return "*";
    case 0x2026: return "...";
    case 0x2192: return "->";
    case 0x20AC: return "EUR";
    case 0xB0: return "deg";
    case 0xAD: case 0x200B: case 0x200D: case 0xFEFF: case 0xFE0F: return "";
    }
    return "?";
}

size_t term_next(const char *s, size_t n, size_t at)
{
    size_t end = at + 1;
    if ((unsigned char)s[at] >= 0xC0)
        while (end < n && end < at + 4 && (s[end] & 0xC0) == 0x80)
            end++;
    return end;
}

size_t term_back(const char *s, size_t at)
{
    size_t from = at - 1;
    while (from && from + 4 > at && (s[from] & 0xC0) == 0x80)
        from--;
    return term_next(s, at, from) == at ? from : at - 1; /* stray bytes go one by one */
}

size_t term_columns(const char *s, size_t n)
{
    size_t columns = 0;
    for (size_t at = 0; at < n; at = term_next(s, n, at))
        columns++;
    return columns;
}

size_t term_bytes(const char *s, size_t n, size_t columns)
{
    size_t at = 0;
    while (at < n && columns--)
        at = term_next(s, n, at);
    return at;
}

void term_cut(char *s, size_t columns)
{
    size_t at = term_bytes(s, strlen(s), columns), last = at ? term_back(s, at) : 0;
    unsigned char c = (unsigned char)s[last];
    if (at - last < (c >= 0xF0 ? 4u : c >= 0xE0 ? 3u : c >= 0xC0 ? 2u : 1u)) /* its buffer ended inside a letter */
        at = last;
    s[at] = '\0';
}

void term_dots(char *s, size_t columns)
{
    size_t n = strlen(s);
    if (columns < 2 || term_bytes(s, n, columns) >= n)
        return;
    strcpy(s + term_bytes(s, n, columns - 2), ".."); /* at least 3 one-byte-or-longer letters go, so it fits */
}

size_t term_typed(int key, char *to)
{
    if (key >= KEY_LETTER)
        return (size_t)glyph_utf8((unsigned)(key - KEY_LETTER), to);
    to[0] = (char)key;
    return key >= 32 && key < 256 && key != 127;
}

const char *term_cell(const char *s, size_t len)
{
    static char one[5];
    unsigned u = (unsigned char)s[0];
    if (len == 1) {
        one[0] = u < 32 || u >= 127 ? '?' : (char)u;
        one[1] = '\0';
        return one;
    }
    u &= 0x3Fu >> (len - 1);
    for (size_t i = 1; i < len; i++)
        u = u << 6 | (s[i] & 63u);
    if (glyph_code(u)) {
        memcpy(one, s, len);
        one[len] = '\0';
        return one;
    }
    const char *near = term_ascii(u);
    return near[0] && !near[1] ? near : "?";
}

char term_plain(char c)
{
    return ((unsigned char)c < 32 && c != '\n' && c != '\t') || c == 127 ? '?' : c;
}

void term_data(const char *s, size_t n)
{
    if (piped || base)
        term_put(s, n);
    else
        while (n--)
            term_putc(term_plain(*s++));
}

void term_text(const char *s)
{
    for (; *s; s++)
        term_putc(*s == '\n' || *s == '\t' ? '?' : term_plain(*s));
}

static char bar[256]; /* term_bar's line */

void term_bar(term_sink *to, int cols, const char *left, const char *keys)
{
    size_t w = cols < 1 ? 0 : cols > 120 ? 120 : (size_t)cols; /* 120 two-byte letters and the codes fit */
    size_t k = strlen(keys), n = 4;
    if (term_columns(left, strlen(left)) + 2 + k > w)
        for (const char *p = keys; (p = strstr(p, "  ")) != NULL;)
            k = strlen(keys = p += 2);
    if (k > w)
        k = w;
    size_t room = w - k - (k && k + 2 < w ? 2 : 0);
    size_t bytes = term_bytes(left, strlen(left), room), used = term_columns(left, bytes);
    if (bytes > sizeof bar - w - 8)
        bytes = sizeof bar - w - 8;
    memcpy(bar, "\x1b[7m", 4);
    for (size_t i = 0; i < bytes; i++)
        bar[n++] = left[i] == '\n' || left[i] == '\t' ? '?' : term_plain(left[i]);
    for (; used < w - k; used++)
        bar[n++] = ' ';
    memcpy(bar + n, keys, k);
    memcpy(bar + n + k, "\x1b[0m", 4);
    to(bar, n + k + 4);
}

int term_key_ready(int ms)
{
    term_flush();
    return plat_key_ready(ms);
}

int term_stop_key(int q)
{
    int c = plat_poll_byte();
    if (c != 27)
        return c == 3 || (q && c == 'q'); /* other keys are dropped */
    if (!plat_key_ready(50))
        return 1; /* Esc alone */
    c = plat_poll_byte(); /* an arrow starts like Esc, with more right behind: read past it */
    if (c == '[' || c == 'O')
        while (plat_key_ready(50) && (c = plat_poll_byte()) >= 0 && !(c >= 0x40 && c <= 0x7E && c != '['))
            ;
    return 0;
}

int term_key_or(int (*idle)(void))
{
    term_flush();
    if (piped || base)
        return KEY_EOF; /* nobody sees the question */
    for (;;) {
        int ringing = alerts_tick();
        if (!plat_key_ready(200)) {
            if (idle && !ringing && idle())
                return KEY_NONE;
            continue;
        }
        int k = plat_read_key();
        if (ringing && k != KEY_EOF) {
            alerts_dismiss(); /* that key only closes the banner */
            continue;
        }
        if ((k == KEY_PAGE_UP || k == KEY_PAGE_DOWN) && plat_scroll(k == KEY_PAGE_UP ? 1 : -1))
            continue; /* else: a full-screen program, or the Mac */
        plat_scroll(0);
        return k;
    }
}

int term_key(void)
{
    return term_key_or(NULL);
}

int term_line(const char *prompt, char *to, size_t size, int secret)
{
    size_t n = 0;
    int too_long = 0;
    term_puts(prompt);
    for (;;) {
        int k = term_key();
        char typed[3];
        size_t bytes;
        if (k == KEY_ENTER)
            break;
        if (k == KEY_EOF || k == 3 || k == 27) {
            term_puts("^C\n");
            to[0] = '\0';
            return -1;
        }
        if (k == KEY_BACKSPACE && n) {
            n = term_back(to, n);
            if (!secret)
                term_puts("\b \b");
        } else if ((bytes = term_typed(k, typed))) {
            if (n + bytes >= size) {
                too_long = secret; /* it cannot be seen, so it must be said */
                continue;
            }
            memcpy(to + n, typed, bytes);
            n += bytes;
            if (!secret)
                term_put(typed, bytes);
        }
    }
    term_putc('\n');
    to[n] = '\0';
    return too_long ? -2 : (int)n;
}

size_t term_ram(void)
{
    return sizeof out + sizeof used + sizeof piped + sizeof base + sizeof erring + sizeof failed + sizeof bar;
}
