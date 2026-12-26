/* The ring between the two cores (sbcring.h). Core 1 makes SBC frames and moves `head`, core 0 takes them and moves
 * `tail`; nothing else is shared while both run, so there is no lock. */
#include <stdatomic.h>
#include <string.h>

#include "sbcring.h"
#include "sound.h"

#define RATE 441             /* samples per 10 ms */
#define UNIT 10000           /* `owed` counts samples in these parts, so no microsecond is lost */
#define LATE_US 400000u      /* what the radio held back is sent late, not left out: the headphones' buffer would never fill again */
#define DRY_US 100000u       /* when nothing waited: no flood when data comes */
#define PER_PACKET 15        /* the count in a packet has 4 bits */

static struct {
    struct ring_work *work;
    uint8_t *slot;           /* one frame each */
    uint32_t slots;
    atomic_uint head, tail;  /* frames ever written and taken */
    atomic_int bitpool, gain; /* core 0 sets them, core 1 reads */
    atomic_int loud;         /* ring_loudest() */
    /* core 1 */
    int staged;              /* samples per channel waiting for a whole frame */
    /* core 0 */
    uint32_t last, owed, played, stamp;
    int running;
} ring;

void ring_init(void *mem, int size)
{
    ring.work = mem;
    ring.slot = (uint8_t *)(ring.work + 1);
    ring.slots = ((uint32_t)size - sizeof *ring.work) / SBC_FRAME_MAX;
    atomic_store(&ring.head, 0);
    atomic_store(&ring.tail, 0);
    atomic_store(&ring.bitpool, SBC_BITPOOL);
    SBC_ENC_PARAMS *enc = &ring.work->enc;
    enc->s16SamplingFreq = SBC_sf44100;
    enc->s16ChannelMode = SBC_JOINT_STEREO;
    enc->s16NumOfSubBands = 8;
    enc->s16NumOfBlocks = 16;
    enc->s16AllocationMethod = SBC_LOUDNESS;
    enc->s16BitPool = SBC_BITPOOL;
    SBC_Encoder_Init(enc);
    ring.stamp = 0;
    sound_drop();
}

void ring_bitpool(int bitpool)
{
    atomic_store(&ring.bitpool, bitpool > SBC_BITPOOL ? SBC_BITPOOL : bitpool < 2 ? 2 : bitpool);
}

void sound_volume(int percent)
{
    int p = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    atomic_store(&ring.gain, 10000 - p * p); /* squared: even steps to the ear. Kept as what is taken off: 0 = full */
}

void sound_drop(void)
{
    ring.staged = 0;
    atomic_store(&ring.tail, atomic_load(&ring.head));
    ring.played = 0;
    ring.owed = 0;
    ring.running = 0;
}

uint32_t sound_played(void) { return ring.played; }

/* ---- core 1 ---- */

int sound_room(void)
{
    uint32_t used = atomic_load_explicit(&ring.head, memory_order_relaxed)
                  - atomic_load_explicit(&ring.tail, memory_order_acquire);
    return (int)(ring.slots - used) * SBC_SAMPLES;
}

void sound_write(const int16_t *lr, int n)
{
    uint32_t head = atomic_load_explicit(&ring.head, memory_order_relaxed);
    int gain = 10000 - atomic_load(&ring.gain);
    struct ring_work *work = ring.work;
    while (n > 0) {
        int take = SBC_SAMPLES - ring.staged;
        if (take > n)
            take = n;
        int loud = atomic_load_explicit(&ring.loud, memory_order_relaxed);
        for (int i = 0; i < take * 2; i++) {
            int v = lr[i] * gain / 10000;
            work->stage[ring.staged * 2 + i] = (int16_t)v;
            if (v > loud)
                loud = v;
        }
        atomic_store_explicit(&ring.loud, loud, memory_order_relaxed);
        ring.staged += take;
        lr += take * 2;
        n -= take;
        if (ring.staged < SBC_SAMPLES)
            break;
        work->enc.s16BitPool = (int16_t)atomic_load(&ring.bitpool);
        work->enc.ps16PcmBuffer = work->stage;
        work->enc.pu8Packet = ring.slot + head % ring.slots * SBC_FRAME_MAX;
        SBC_Encoder(&work->enc);
        ring.staged = 0;
        atomic_store_explicit(&ring.head, ++head, memory_order_release);
    }
}

/* ---- core 0 ---- */

int ring_loudest(void) { return atomic_exchange(&ring.loud, 0); }

void ring_rest(void)
{
    ring.running = 0;
}

static const uint8_t *frame(uint32_t at) { return ring.slot + at % ring.slots * SBC_FRAME_MAX; }
static int length(const uint8_t *f) { return 13 + 2 * f[2]; } /* byte 2 of a frame is its bitpool */

/* How many of the waiting frames go in the next packet, and whether their time has come. */
static int packet(int max)
{
    uint32_t tail = atomic_load_explicit(&ring.tail, memory_order_relaxed);
    uint32_t waiting = atomic_load_explicit(&ring.head, memory_order_acquire) - tail;
    int n = 0, size = 1;
    while (n < PER_PACKET && (uint32_t)n < waiting && size + length(frame(tail + n)) <= max)
        size += length(frame(tail + n++));
    return ring.owed >= (uint32_t)n * SBC_SAMPLES * UNIT ? n : 0;
}

int ring_due(uint32_t now_us, int max)
{
    uint32_t gone = ring.running ? now_us - ring.last : 0;
    ring.last = now_us;
    ring.running = 1;
    if (gone > LATE_US)
        gone = LATE_US;
    ring.owed += gone * RATE;
    uint32_t most = atomic_load(&ring.head) == atomic_load(&ring.tail) ? DRY_US : LATE_US;
    if (ring.owed > most * RATE)
        ring.owed = most * RATE;
    return packet(max);
}

int ring_packet(uint8_t *out, int max, uint32_t *stamp)
{
    int n = packet(max), size = 1;
    if (!n)
        return 0;
    uint32_t tail = atomic_load_explicit(&ring.tail, memory_order_relaxed);
    for (int i = 0; i < n; i++) {
        const uint8_t *f = frame(tail + i);
        memcpy(out + size, f, (size_t)length(f));
        size += length(f);
    }
    out[0] = (uint8_t)n;
    atomic_store_explicit(&ring.tail, tail + (uint32_t)n, memory_order_release);
    ring.owed -= (uint32_t)n * SBC_SAMPLES * UNIT;
    ring.played += (uint32_t)n * SBC_SAMPLES;
    *stamp = ring.stamp;
    ring.stamp += (uint32_t)n * SBC_SAMPLES;
    return size;
}
