#include "hidkeys.h"
#include <string.h>

#define CTRL 0x11
#define SHIFT 0x22
#define ALT 0x44
#define GUI 0x88
#define FIRST_MS 400 /* until a held key repeats */
#define NEXT_MS 35
#define CAPS 57

static uint8_t ring[128], down[HIDKEYS_MAX], held, held_mods, caps;
static unsigned head, tail, next_ms;

static void put(const char *s, size_t n)
{
    if (sizeof ring - (head - tail) < n)
        return; /* whole keys only */
    while (n--)
        ring[head++ % sizeof ring] = (uint8_t)*s++;
}

static void type(uint8_t mods, uint8_t u)
{
    static const char plain[] = "1234567890\r\x1b\x7f\t -=[]\\\\;'`,./", shifted[] = "!@#$%^&*()\r\x1b\x7f\t _+{}||:\"~<>?";
    static const char pad[] = "/*-+\r1234567890.";
    static const char *const nav[] = { "H", "5~", "3~", "F", "6~", "C", "D", "B", "A" }; /* usages 74..82 */
    char out[8] = "\x1b";
    if (mods & GUI)
        return;
    if (u >= 74 && u <= 82) {
        int word = u >= 79 && (mods & (CTRL | ALT));
        int shift = (u == 81 || u == 82) && (mods & SHIFT); /* Down, Up */
        strcpy(out + 1, word ? "[1;5" : shift ? "[1;2" : "[");
        strcat(out, nav[u - 74]);
        put(out, strlen(out));
        return;
    }
    char c;
    if (u >= 4 && u <= 29)
        c = (char)((!(mods & SHIFT) == !caps ? 'a' : 'A') + u - 4);
    else if (u >= 30 && u <= 56)
        c = (mods & SHIFT ? shifted : plain)[u - 30];
    else if (u >= 84 && u <= 99)
        c = pad[u - 84];
    else if (u == 100) /* the extra key of ISO keyboards */
        c = mods & SHIFT ? '|' : '\\';
    else
        return;
    if ((mods & CTRL) && c >= '@' && c < 127)
        c &= 31;
    out[1] = c;
    if ((mods & ALT) && c != 27)
        put(out, 2);
    else
        put(out + 1, 1);
}

void hidkeys_report(uint8_t mods, const uint8_t keys[HIDKEYS_MAX], unsigned now_ms)
{
    if (keys[0] >= 1 && keys[0] <= 3)
        return; /* too many keys at once: the keyboard cannot tell which */
    for (int i = 0; i < HIDKEYS_MAX; i++) {
        uint8_t u = keys[i];
        if (!u || memchr(down, u, sizeof down))
            continue;
        if (u == CAPS) {
            caps = !caps;
            continue;
        }
        type(mods, u);
        held = u;
        next_ms = now_ms + FIRST_MS;
    }
    memcpy(down, keys, sizeof down);
    held_mods = mods;
    if (held && !memchr(down, held, sizeof down))
        held = 0;
}

void hidkeys_release(void)
{
    memset(down, 0, sizeof down);
    held = 0;
}

int hidkeys_get(unsigned now_ms)
{
    if (head == tail && held && (int)(now_ms - next_ms) >= 0) {
        type(held_mods, held);
        next_ms = now_ms + NEXT_MS;
    }
    return head == tail ? -1 : ring[tail++ % sizeof ring];
}
