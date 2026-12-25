/* Deflate (RFC 1951) and the head of gzip (RFC 1952). No buffers of its own; damaged input ends it, never the system. */
#include "inflate.h"
#include <string.h>

static unsigned byte(struct inflate *z)
{
    int c = z->bad ? -1 : z->next(z->arg);
    if (c < 0)
        z->bad = 1;
    return c < 0 ? 0 : (unsigned)c;
}

static unsigned bits(struct inflate *z, int n)
{
    while (z->left < (unsigned)n) {
        z->hold |= byte(z) << z->left;
        z->left += 8;
    }
    unsigned v = z->hold & ((1u << n) - 1);
    z->hold >>= n;
    z->left -= (unsigned)n;
    return v;
}

/* From the length of each code to the codes. 0 = the lengths cannot be right */
static int codes(struct inflate_codes *h, const unsigned char *len, int n)
{
    uint16_t at[17] = { 0 };
    int free = 1;
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++)
        h->count[len[i]]++;
    h->count[0] = 0;
    for (int i = 1; i < 16; i++) {
        free = 2 * free - h->count[i];
        if (free < 0)
            return 0;
        at[i + 1] = (uint16_t)(at[i] + h->count[i]);
    }
    for (int i = 0; i < n; i++)
        if (len[i])
            h->symbol[at[len[i]]++] = (uint16_t)i;
    return 1;
}

static int symbol(struct inflate *z, const struct inflate_codes *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16 && !z->bad; len++) {
        int count = h->count[len];
        code |= (int)bits(z, 1);
        if (code - first < count)
            return h->symbol[index + code - first];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    z->bad = 1;
    return 0;
}

/* The two code tables of a block, packed themselves */
static void tables(struct inflate *z)
{
    static const unsigned char order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    int near = (int)bits(z, 5) + 257, all = near + (int)bits(z, 5) + 1, n = (int)bits(z, 4) + 4, i = 0;
    if (near > 286 || all - near > 30) {
        z->bad = 1;
        return;
    }
    memset(z->len, 0, sizeof z->len);
    for (int k = 0; k < n; k++)
        z->len[order[k]] = (unsigned char)bits(z, 3);
    if (!codes(&z->far, z->len, 19))
        z->bad = 1;
    while (i < all && !z->bad) {
        int s = symbol(z, &z->far), again = 1, value = s;
        if (s > 15) {
            if (s == 16 && !i)
                z->bad = 1;
            value = s == 16 && i ? z->len[i - 1] : 0;
            again = s == 16 ? 3 + (int)bits(z, 2) : s == 17 ? 3 + (int)bits(z, 3) : 11 + (int)bits(z, 7);
        }
        if (again > all - i)
            z->bad = 1;
        for (; again && i < all; again--)
            z->len[i++] = (unsigned char)value;
    }
    if (!codes(&z->near, z->len, near) || !codes(&z->far, z->len + near, all - near))
        z->bad = 1;
}

static void put(struct inflate *z, unsigned c)
{
    if (z->n == z->size) { /* all of it is taken and stays there for repeats; it is written over from the start */
        if (!z->full || !z->full(z->arg, z->n)) {
            z->bad = 1;
            return;
        }
        z->n = 0;
    }
    z->out[z->n++] = (unsigned char)c;
}

int inflate(struct inflate *z)
{
    size_t total = 0; /* how far back a repeat may go */
    z->n = 0;
    z->hold = z->left = 0;
    z->bad = 0;
    for (int last = 0; !last && !z->bad; ) {
        last = (int)bits(z, 1);
        unsigned kind = bits(z, 2);
        if (kind == 0) {
            z->hold = z->left = 0;
            unsigned len = byte(z);
            len |= byte(z) << 8;
            unsigned check = byte(z);
            check |= byte(z) << 8;
            if ((len ^ check) != 0xffff)
                z->bad = 1;
            for (; len && !z->bad; len--, total++)
                put(z, byte(z));
            continue;
        }
        if (kind == 1) {
            for (int i = 0; i < 288; i++)
                z->len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            codes(&z->near, z->len, 288);
            memset(z->len, 5, 30);
            codes(&z->far, z->len, 30);
        } else if (kind == 2)
            tables(z);
        else
            z->bad = 1;
        while (!z->bad) {
            int s = symbol(z, &z->near);
            if (s == 256)
                break;
            if (s < 256) {
                put(z, (unsigned)s);
                total++;
                continue;
            }
            s -= 257;
            int extra = s < 8 || s == 28 ? 0 : s / 4 - 1;
            size_t len = (s < 8 ? (size_t)s : s == 28 ? 255 : (size_t)(4 + s % 4) << extra) + 3 + bits(z, extra);
            int d = symbol(z, &z->far);
            extra = d < 4 ? 0 : d / 2 - 1;
            size_t back = (d < 4 ? (size_t)d : (size_t)(2 + d % 2) << extra) + 1 + bits(z, extra);
            if (s > 28 || d > 29 || back > total || (!z->full && len > z->size - z->n) || (z->full && back > z->size))
                z->bad = 1;
            total += len;
            for (; len && !z->bad; len--)
                put(z, z->out[z->n >= back ? z->n - back : z->n + z->size - back]);
        }
    }
    if (!z->bad && z->full && z->n && !z->full(z->arg, z->n))
        z->bad = 1;
    return !z->bad;
}

int inflate_gzip(struct inflate *z)
{
    unsigned char head[10];
    z->bad = 0;
    for (int i = 0; i < 10; i++)
        head[i] = (unsigned char)byte(z);
    if (z->bad || head[0] != 0x1f || head[1] != 0x8b || head[2] != 8 || head[3] & 0xe0)
        return 0;
    if (head[3] & 4) { /* more data */
        unsigned n = byte(z);
        for (n |= byte(z) << 8; n && !z->bad; n--)
            byte(z);
    }
    for (int text = 8; text < 32; text <<= 1) /* a name, a note */
        if (head[3] & text)
            while (byte(z))
                ;
    if (head[3] & 2)
        byte(z), byte(z);
    return !z->bad && inflate(z);
}
