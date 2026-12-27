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
#define AAC_SLOT 704         /* 2 bytes of length, then the frame as it goes out (LATM) */
#define AAC_SAMPLES 1024
#define AAC_MOST (AAC_SLOT - 2 - 9) /* of the frame as the file has it */

static struct {
    struct ring_work *work;
    uint8_t *slot;           /* one frame each */
    uint32_t slots;
    int aac, aac_next;       /* MEASURING */
    int sent;                /* core 0: bytes of the oldest AAC frame that went out */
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
    ring.aac = ring.aac_next;
    ring.slots = ((uint32_t)size - sizeof *ring.work) / (ring.aac ? AAC_SLOT : SBC_FRAME_MAX);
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

/* Headphones that take a volume (AVRCP) are turned down there, the only way for AAC sent as it is; else SBC is made quieter. */
static int percent_now = 100, absolute;
int ring_percent(void) { return percent_now; }
void ring_absolute(int on) { absolute = on; }

void sound_volume(int percent)
{
    int p = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    percent_now = p;
    atomic_store(&ring.gain, 10000 - p * p); /* squared: even steps to the ear. Kept as what is taken off: 0 = full */
}

void sound_drop(void)
{
    ring.staged = 0;
    atomic_store(&ring.tail, atomic_load(&ring.head));
    ring.played = 0;
    ring.owed = 0;
    ring.running = 0;
    ring.sent = 0;
}

/* Videos send their AAC as it is unless `bt aac off` or the headphones have none; songs are made here, so always SBC.
 * The player says which it is before it calls the headphones: sound_aac(NULL, 1) a video, sound_aac(NULL, 2) songs. */
static int aac_off, aac_refused;
void ring_aac(int on) { aac_off = !on; ring.aac_next = on; }
void ring_no_aac(void) { aac_refused = 1; ring.aac_next = 0; }
int ring_is_aac(void) { return ring.aac; }
static uint32_t per_slot(void) { return ring.aac ? AAC_SAMPLES : SBC_SAMPLES; }

uint32_t sound_played(void) { return ring.played; }

/* ---- core 1 ---- */

int sound_room(void)
{
    uint32_t used = atomic_load_explicit(&ring.head, memory_order_relaxed)
                  - atomic_load_explicit(&ring.tail, memory_order_acquire);
    return (int)((ring.slots - used) * per_slot());
}

void sound_write(const int16_t *lr, int n)
{
    uint32_t head = atomic_load_explicit(&ring.head, memory_order_relaxed);
    int gain = absolute ? 10000 : 10000 - atomic_load(&ring.gain);
    struct ring_work *work = ring.work;
    if (ring.aac)
        return;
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

/* An AudioMuxElement with its StreamMuxConfig in it (what A2DP asks for): 45 bits that always say "AAC-LC, 44.1 kHz,
 * stereo", the length, then the frame, so everything behind the 45 bits stands 5 bits late. */
int sound_aac(const uint8_t *au, int n)
{
    if (!au && (n == 1 || n == 2))
        ring.aac_next = n == 1 && !aac_off && !aac_refused;
    if (!au || !ring.aac)
        return ring.aac_next;
    if (n <= 0 || n > AAC_MOST)
        return 1; /* 23 ms are missing: no such frame at 128 kbit/s */
    uint32_t head = atomic_load_explicit(&ring.head, memory_order_relaxed);
    uint8_t *slot = ring.slot + head % ring.slots * AAC_SLOT, *out = slot + 2;
    memcpy(out, "\x20\x00\x12\x10\x1f", 5);
    int at = 5, left = 0xE0; /* the top 5 bits of the next byte */
    for (int rest = n;; rest -= 255) {
        int b = rest >= 255 ? 255 : rest;
        out[at++] = (uint8_t)(left | b >> 5);
        left = (b << 3) & 0xFF;
        if (b != 255)
            break;
    }
    for (int i = 0; i < n; i++) {
        out[at++] = (uint8_t)(left | au[i] >> 5);
        left = (au[i] << 3) & 0xFF;
    }
    out[at++] = (uint8_t)left;
    slot[0] = (uint8_t)at;
    slot[1] = (uint8_t)(at >> 8);
    atomic_store_explicit(&ring.head, head + 1, memory_order_release);
    return 1;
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
    if (ring.aac)
        return waiting && ring.owed >= AAC_SAMPLES * UNIT;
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

int ring_packet(uint8_t *out, int max, uint32_t *stamp, int *marker)
{
    int n = packet(max), size = 1;
    *marker = 0;
    if (!n)
        return 0;
    uint32_t tail = atomic_load_explicit(&ring.tail, memory_order_relaxed);
    if (ring.aac) {
        const uint8_t *slot = ring.slot + tail % ring.slots * AAC_SLOT;
        int len = slot[0] | slot[1] << 8, take = len - ring.sent > max ? max : len - ring.sent;
        memcpy(out, slot + 2 + ring.sent, (size_t)take);
        ring.sent += take;
        *stamp = ring.stamp;
        if (ring.sent == len) {
            *marker = 1;
            ring.sent = 0;
            atomic_store_explicit(&ring.tail, tail + 1, memory_order_release);
            ring.owed -= AAC_SAMPLES * UNIT;
            ring.played += AAC_SAMPLES;
            ring.stamp += AAC_SAMPLES;
        }
        return take;
    }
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
