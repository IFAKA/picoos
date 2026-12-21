/* Terminal bytes -> keys, shared by every platform. */
#include "keys.h"
#include "plat.h"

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
    if (intro != '[' && intro != 'O')
        return KEY_NONE;
    int param = 0, final, more = 0;
    for (;;) {
        final = byte(50);
        if (final < 0)
            return KEY_NONE;
        if (final >= '0' && final <= '9') {
            if (!more && param < 1000)
                param = param * 10 + final - '0';
        } else if (final == ';') {
            more = 1;
        } else {
            break;
        }
    }
    switch (final) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '~':
        if (param == 1 || param == 7) return KEY_HOME;
        if (param == 4 || param == 8) return KEY_END;
        if (param == 3) return KEY_DELETE;
        return KEY_NONE;
    default: return KEY_NONE;
    }
}
