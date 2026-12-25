#ifndef INFLATE_H
#define INFLATE_H
#include <stddef.h>
#include <stdint.h>

/* Unpacks deflate, the packing inside gzip, zlib and PNG. One for the whole system: Telegram's answers, web pages. */
struct inflate_codes { /* how many codes have each length, and what they stand for */
    uint16_t count[16], symbol[288];
};

struct inflate {
    unsigned char *out; /* what is unpacked goes here; it is read again for repeats */
    size_t size, n;     /* its size, and how much is in it */
    int (*next)(void *arg);                 /* the next packed byte, -1 = there are no more */
    int (*full)(void *arg, size_t n);       /* NULL: out must hold everything. Else out is a ring of 32 KB: take its n bytes, 0 = stop */
    void *arg;
    unsigned hold, left; /* the bits of the byte that is being read */
    int bad;
    struct inflate_codes near, far;
    unsigned char len[320];
};

int inflate(struct inflate *z);      /* one stream; 1 = all of it is unpacked and right */
int inflate_gzip(struct inflate *z); /* the same after the head of a gzip file */
#endif
