/* Terminal bytes -> keys, shared by every platform. */
#include "keys.h"
#include "plat.h"
#include <string.h>

/* Alt and a key, for what a US keyboard does not have: ñ Ñ á é í ó ú ü ¿ ¡ */
static const char alt_keys[] = "nNaeiouy/1";
static const unsigned char alt_letters[] = { 0xF1, 0xD1, 0xE1, 0xE9, 0xED, 0xF3, 0xFA, 0xFC, 0xBF, 0xA1 };
_Static_assert(sizeof alt_letters == sizeof alt_keys - 1, "a letter for each key");

int keys_read(int (*byte)(int timeout_ms))
{
    int c = byte(-1);
    if (c < 0)
        return KEY_EOF;
    if (c == '\r' || c == '\n')
        return KEY_ENTER;
    if (c == 127 || c == 8)
        return KEY_BACKSPACE;
    if (c != 27)
        return c;

    int intro = byte(50);
    if (intro < 0)
        return 27; /* Esc alone */
    if (intro == 127 || intro == 8)
        return 'W' & 31; /* Alt-Delete: the same as Ctrl-W */
    if (intro == 'b')
        return KEY_WORD_LEFT;
    if (intro == 'f')
        return KEY_WORD_RIGHT;
    const char *alt = intro ? strchr(alt_keys, intro) : NULL;
    if (alt)
        return KEY_LETTER + alt_letters[alt - alt_keys];
    if (intro != '[' && intro != 'O')
        return KEY_NONE;
    int param = 0, final, more = 0, mod = 0; /* mod: what follows the ; */
    for (;;) {
        final = byte(50);
        if (final < 0)
            return KEY_NONE;
        if (final >= '0' && final <= '9') {
            if (!more && param < 1000)
                param = param * 10 + final - '0';
            else if (more && mod < 1000)
                mod = mod * 10 + final - '0';
        } else if (final == ';') {
            more = 1;
        } else {
            break;
        }
    }
    switch (final) {
    case 'A': return mod == 2 ? KEY_PAGE_UP : KEY_UP; /* 2: Shift */
    case 'B': return mod == 2 ? KEY_PAGE_DOWN : KEY_DOWN;
    case 'C': return more ? KEY_WORD_RIGHT : KEY_RIGHT;
    case 'D': return more ? KEY_WORD_LEFT : KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '~':
        if (param == 1 || param == 7) return KEY_HOME;
        if (param == 4 || param == 8) return KEY_END;
        if (param == 3) return KEY_DELETE;
        if (param == 5) return KEY_PAGE_UP;
        if (param == 6) return KEY_PAGE_DOWN;
        return KEY_NONE;
    default: return KEY_NONE;
    }
}
