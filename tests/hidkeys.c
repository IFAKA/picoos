/* Keyboard reports -> hidkeys.c -> keys.c, as on the Pico. */
#include <stdio.h>
#include <string.h>
#include "hidkeys.h"
#include "keys.h"
#include "plat.h"

static unsigned t;
static int byte(int ms) { (void)ms; return hidkeys_get(t); }
static int bad;

static void is(const char *what, int got, int want)
{
    if (got != want)
        bad = 1, printf("hidkeys: %s: got %d, want %d\n", what, got, want);
}

static void report(int mods, int a, int b)
{
    uint8_t k[HIDKEYS_MAX] = { (uint8_t)a, (uint8_t)b };
    hidkeys_report((uint8_t)mods, k, t);
}

static int press(int mods, int usage)
{
    report(mods, usage, 0);
    int c = keys_read(byte);
    report(0, 0, 0);
    return c;
}

int main(void)
{
    const char *low = "abcdefghijklmnopqrstuvwxyz1234567890", *up = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()";
    for (int i = 0; i < 36; i++) {
        is("plain", press(0, 4 + i), low[i]);
        is("shift", press(2, 4 + i), up[i]);
    }
    static const struct { int mods, usage, want; } k[] = {
        { 0, 40, KEY_ENTER }, { 0, 41, 27 }, { 0, 42, KEY_BACKSPACE }, { 0, 43, 9 }, { 0, 44, ' ' }, { 0, 45, '-' },
        { 2, 46, '+' }, { 0, 47, '[' }, { 0, 48, ']' }, { 2, 49, '|' }, { 0, 51, ';' }, { 2, 52, '"' }, { 2, 53, '~' },
        { 0, 54, ',' }, { 0, 55, '.' }, { 0, 56, '/' }, { 32, 56, '?' }, { 0, 74, KEY_HOME }, { 0, 76, KEY_DELETE },
        { 0, 77, KEY_END }, { 0, 79, KEY_RIGHT }, { 0, 80, KEY_LEFT }, { 0, 81, KEY_DOWN }, { 0, 82, KEY_UP },
        { 1, 79, KEY_WORD_RIGHT }, { 4, 80, KEY_WORD_LEFT }, { 1, 22, 19 }, { 16, 20, 17 }, { 4, 42, 23 },
        { 0, 84, '/' }, { 0, 88, KEY_ENTER }, { 0, 98, '0' }, { 0, 99, '.' }, { 8, 4, KEY_EOF }, { 0, 58, KEY_EOF },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        char what[40];
        snprintf(what, sizeof what, "mods %d usage %d", k[i].mods, k[i].usage);
        is(what, press(k[i].mods, k[i].usage), k[i].want);
    }
    /* Alt and a key is a Spanish letter to picoos */
    is("alt n", press(4, 17), KEY_LETTER + 0xF1);
    is("alt shift n", press(6, 17), KEY_LETTER + 0xD1);
    is("shift up", press(2, 82), KEY_PAGE_UP);
    is("shift down", press(2, 81), KEY_PAGE_DOWN);
    is("page up", press(0, 75), KEY_PAGE_UP);
    is("page down", press(0, 78), KEY_PAGE_DOWN);
    is("alt /", press(4, 56), KEY_LETTER + 0xBF);
    is("alt 1", press(4, 30), KEY_LETTER + 0xA1);
    is("alt b stays a word move", press(4, 5), KEY_WORD_LEFT);
    press(0, 57);
    is("caps a", press(0, 4), 'A');
    is("caps shift a", press(2, 4), 'a');
    is("caps 1", press(0, 30), '1');
    press(0, 57);
    /* fast typing: b goes down before a is up */
    report(0, 4, 0); report(0, 4, 5); report(0, 5, 0); report(0, 0, 0);
    is("roll 1", byte(0), 'a'); is("roll 2", byte(0), 'b'); is("roll end", byte(0), -1);
    /* too many keys at once keeps what was down */
    report(0, 4, 0); report(0, 1, 1); report(0, 4, 0);
    is("overrun", byte(0), 'a'); is("overrun once", byte(0), -1);
    t += 399; is("not yet", byte(0), -1);
    t += 1; is("repeat", byte(0), 'a'); is("one repeat", byte(0), -1);
    t += 35; is("repeat 2", byte(0), 'a');
    hidkeys_release(); t += 1000; is("gone", byte(0), -1);
    /* nobody reads: old keys stay whole, new ones are dropped */
    for (int i = 0; i < 100; i++) { report(0, 82, 0); report(0, 0, 0); }
    int n = 0;
    while ((n < 200) && keys_read(byte) == KEY_UP) n++;
    is("full ring", n, 42);
    if (!bad) puts("hidkeys: ok");
    return bad;
}
