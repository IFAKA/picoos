/* See flac.h. Each sample is guessed from the ones before it (one of FLAC's fixed guesses) and only the error is written. */
#include <stdlib.h>
#include <string.h>

#include "flac.h"

struct bits {
    uint8_t *out;
    size_t n;
    uint32_t hold;
    int have;
};

static void put(struct bits *b, uint32_t v, int bits) /* 24 at most */
{
    b->hold = b->hold << bits | (v & ((1u << bits) - 1));
    for (b->have += bits; b->have >= 8; b->have -= 8)
        b->out[b->n++] = (uint8_t)(b->hold >> (b->have - 8));
}

static unsigned crc(const uint8_t *p, size_t n, unsigned poly, int width)
{
    unsigned c = 0, top = 1u << (width - 1), all = (top << 1) - 1;
    while (n--) {
        c ^= (unsigned)*p++ << (width - 8);
        for (int i = 0; i < 8; i++)
            c = (c & top ? c << 1 ^ poly : c << 1) & all;
    }
    return c;
}

static int32_t error(const int16_t *s, int i, int order)
{
    switch (order) {
    case 0: return s[i];
    case 1: return s[i] - s[i - 1];
    case 2: return s[i] - 2 * s[i - 1] + s[i - 2];
    default: return s[i] - 3 * s[i - 1] + 3 * s[i - 2] - s[i - 3];
    }
}

void flac_start(uint8_t *out)
{
    /* sizes and length are "not known" (0), but the block size must be told; 16000 Hz, 1 channel, 16 bits */
    static const uint8_t head[] = { 'f', 'L', 'a', 'C', 0x80, 0, 0, 34, FLAC_BLOCK >> 8, FLAC_BLOCK & 255, FLAC_BLOCK >> 8,
                                    FLAC_BLOCK & 255, 0, 0, 0, 0, 0, 0, 0x03, 0xE8, 0x00, 0xF0 };
    memset(out, 0, FLAC_HEAD);
    memcpy(out, head, sizeof head);
}

size_t flac_block(uint8_t *out, const int16_t *s, unsigned nr)
{
    struct bits b = { out, 0, 0, 0 };
    int order = 0, k = 0;
    uint32_t best = 0;
    for (int o = 0; o < 4; o++) {
        uint32_t sum = 0;
        for (int i = 3; i < FLAC_BLOCK; i++)
            sum += (uint32_t)abs(error(s, i, o));
        if (!o || sum < best)
            best = sum, order = o;
    }
    uint32_t mean = best * 2 / FLAC_BLOCK;
    while (k < 14 && mean >> (k + 1))
        k++;
    put(&b, 0xFFF8, 16);
    put(&b, 0x7508, 16); /* the block size follows, 16 kHz; one channel, 16 bits */
    if (nr < 128) {
        put(&b, nr, 8);
    } else {
        put(&b, 0xC0 | nr >> 6, 8);
        put(&b, 0x80 | (nr & 63), 8);
    }
    put(&b, FLAC_BLOCK - 1, 16);
    put(&b, crc(out, b.n, 0x07, 8), 8);
    size_t body = b.n;
    put(&b, (8u | (unsigned)order) << 1, 8);
    for (int i = 0; i < order; i++)
        put(&b, (uint16_t)s[i], 16);
    put(&b, 0, 6);
    put(&b, (uint32_t)k, 4);
    for (int i = order; i < FLAC_BLOCK; i++) {
        int32_t e = error(s, i, order);
        uint32_t u = e < 0 ? (uint32_t)(-e) * 2 - 1 : (uint32_t)e * 2, zeros = u >> k;
        if (b.n + zeros / 8 + 8 > FLAC_ROOM - 2) { /* too wild for this: the samples as they are */
            b.n = body;
            b.have = 0;
            put(&b, 1 << 1, 8);
            for (int j = 0; j < FLAC_BLOCK; j++)
                put(&b, (uint16_t)s[j], 16);
            break;
        }
        for (; zeros >= 16; zeros -= 16)
            put(&b, 0, 16);
        put(&b, 1, (int)zeros + 1);
        put(&b, u, k);
    }
    if (b.have)
        put(&b, 0, 8 - b.have);
    unsigned sum = crc(out, b.n, 0x8005, 16);
    put(&b, sum, 16);
    return b.n;
}
