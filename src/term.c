#include <string.h>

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
    static char one[2];
    if ((u >= 0xC0 && u <= 0xFF) || (u >= 32 && u < 127)) {
        one[0] = u < 127 ? (char)u : latin[u - 0xC0];
        return one;
    }
    switch (u) {
    case 0xA0: return " ";
    case 0xA1: return "!";
    case 0x2018: case 0x2019: return "'";
    case 0x201C: case 0x201D: case 0xAB: case 0xBB: return "\"";
    case 0x2013: case 0x2014: case 0x2212: return "-";
    case 0x2022: case 0xB7: return "*";
    case 0x2026: return "...";
    case 0x2192: return "->";
    case 0x20AC: return "EUR";
    case 0xB0: return "deg";
    case 0xAD: case 0x200B: case 0xFEFF: case 0xFE0F: return "";
    }
    return "?";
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

int term_key(void)
{
    term_flush();
    if (piped || base)
        return KEY_EOF; /* nobody sees the question */
    for (;;) {
        int ringing = alerts_tick();
        if (!plat_key_ready(200))
            continue;
        int k = plat_read_key();
        if (!ringing || k == KEY_EOF)
            return k;
        alerts_dismiss(); /* that key only closes the banner */
    }
}

int term_line(const char *prompt, char *to, size_t size, int secret)
{
    size_t n = 0;
    int too_long = 0;
    term_puts(prompt);
    for (;;) {
        int k = term_key();
        if (k == KEY_ENTER)
            break;
        if (k == KEY_EOF || k == 3 || k == 27) {
            term_puts("^C\n");
            to[0] = '\0';
            return -1;
        }
        if (k == KEY_BACKSPACE && n) {
            n--;
            if (!secret)
                term_puts("\b \b");
        } else if (k >= 32 && k < (secret ? 256 : 127)) {
            if (n + 1 >= size) {
                too_long = secret; /* it cannot be seen, so it must be said */
                continue;
            }
            to[n++] = (char)k;
            if (!secret)
                term_putc((char)k);
        }
    }
    term_putc('\n');
    to[n] = '\0';
    return too_long ? -2 : (int)n;
}

size_t term_ram(void)
{
    return sizeof out + sizeof used + sizeof piped + sizeof base + sizeof erring + sizeof failed;
}
