/* 16 kHz, 16 bit, one channel -> FLAC (lossless, about half the size), block by block. No memory of its own. */
#ifndef PICOOS_FLAC_H
#define PICOOS_FLAC_H
#include <stddef.h>
#include <stdint.h>
enum { FLAC_HEAD = 42, FLAC_BLOCK = 800, FLAC_ROOM = 3 * FLAC_BLOCK }; /* bytes: the start; samples; the most a block can take */
void flac_start(uint8_t *out);                                   /* FLAC_HEAD bytes */
size_t flac_block(uint8_t *out, const int16_t *s, unsigned nr);  /* nr: 0, 1, 2, ... below 2048; its bytes */
#endif
