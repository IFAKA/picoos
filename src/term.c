#include <string.h>

#include "os.h"

static char out[1024];
static size_t used;

void term_flush(void)
{
    if (used)
        plat_write(out, used);
    used = 0;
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

void term_text(const char *s)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        term_putc(c < 32 || c == 127 ? '?' : (char)c);
    }
}

int term_key(void)
{
    term_flush();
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

size_t term_ram(void)
{
    return sizeof out + sizeof used;
}
