/* The characters past ASCII that the Pico's font draws. A screen cell holds its code, 1..GLYPHS:
 * first the Spanish letters, then lines and signs. */
#ifndef GLYPHS_H
#define GLYPHS_H

#include <stdint.h>

static const uint16_t glyph_unicode[] = {
    0xF1, 0xD1, 0xE1, 0xE9, 0xED, 0xF3, 0xFA, 0xFC, 0xBF, 0xA1,        /* ñ Ñ á é í ó ú ü ¿ ¡ */
    0x2500, 0x2502, 0x250C, 0x2510, 0x2514, 0x2518, 0x251C, 0x2524, 0x252C, 0x2534, 0x253C,
    0x2588, 0x2591, 0xB7, 0x2026, 0x2190, 0x2191, 0x2192, 0x2193,      /* block shade dot ... arrows */
};
#define GLYPH_LETTERS 10
#define GLYPHS (int)(sizeof glyph_unicode / sizeof glyph_unicode[0])

static inline int glyph_code(unsigned u) /* 0: the font does not have it */
{
    for (int i = 0; i < GLYPHS; i++)
        if (glyph_unicode[i] == u)
            return i + 1;
    return 0;
}

static inline int glyph_utf8(unsigned u, char *to) /* to holds 3 bytes; returns how many */
{
    if (u < 0x80) {
        to[0] = (char)u;
        return 1;
    }
    if (u < 0x800) {
        to[0] = (char)(0xC0 | u >> 6);
        to[1] = (char)(0x80 | (u & 63));
        return 2;
    }
    to[0] = (char)(0xE0 | u >> 12);
    to[1] = (char)(0x80 | (u >> 6 & 63));
    to[2] = (char)(0x80 | (u & 63));
    return 3;
}

#endif
