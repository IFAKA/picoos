/* What waits to be heard: whole SBC frames in a ring, and when they are due. sound_pico.c sends them;
 * the core 1 side and sound_drop(), sound_played(), sound_volume() are in sound.h. No radio here. */
#ifndef PICOOS_SBCRING_H
#define PICOOS_SBCRING_H
#include <stdint.h>

#include "sbc_encoder.h"

#define SBC_BITPOOL 53      /* the most we ask for */
#define SBC_SAMPLES 128     /* per channel in one frame */
#define SBC_FRAME_MAX 119   /* bytes: joint stereo, 16 blocks, 8 subbands, bitpool 53 */

/* What core 1 works with. ring_init() puts it at the front of `mem` (aligned for it), the frames that wait behind it. */
struct ring_work {
    int16_t stage[SBC_SAMPLES * 2];
    SBC_ENC_PARAMS enc;
};

void ring_init(void *mem, int size);
void ring_bitpool(int bitpool);              /* what the other side takes; used from the next frame on */
int ring_loudest(void);                      /* of 32767, after the volume: what was encoded since the last call */
void ring_rest(void);                        /* the clock stops: nothing falls due until the next ring_due() */
int ring_due(uint32_t now_us, int max);      /* frames that should leave now in a payload of `max` bytes; 0 = wait */
/* The frames ring_due() counted, after their count byte. Returns the bytes; *stamp: the RTP time of the first. */
int ring_packet(uint8_t *out, int max, uint32_t *stamp, int *marker);
/* MEASURING: AAC as it is in place of SBC, from the next ring_init() on. A frame may take several packets; *marker
 * is 1 on its last one (always 0 for SBC). */
void ring_aac(int on);
void ring_no_aac(void);
int ring_percent(void);                      /* what sound_volume() last gave */
void ring_absolute(int on);                  /* 1: the headphones turn themselves down, so SBC is made at full */ /* these headphones have none: SBC from the next ring_init() on */
int ring_is_aac(void); /* what the ring holds now */

#endif
