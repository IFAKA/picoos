/* The ring of src/sound.c with a clock of our own. `sound-test CASE`; `sound-test sbc PCM SBC [VOLUME]` encodes a file. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sbcring.h"
#include "sound.h"

#define MTU 660 /* 5 frames of 119 and the count */
static struct {
    struct ring_work work;
    uint8_t frames[100][SBC_FRAME_MAX];
} mem;
static uint8_t out[2048];
static int16_t pcm[2 * 128 * 100];
static int marker;
    uint32_t stamp;

static void fill(int frames)
{
    ring_init(&mem, sizeof mem);
    sound_volume(100);
    for (int i = 0; i < 2 * 128 * frames; i++)
        pcm[i] = (int16_t)(i * 37);
    sound_write(pcm, 128 * frames);
}

/* polls every `step` us from `from` to `to`, sending all that is due; returns the frames sent */
static int play(uint32_t from, uint32_t to, uint32_t step)
{
    int frames = 0;
    for (uint32_t t = from; t - from <= to - from; t += step)
        for (int due = ring_due(t, MTU); due && ring_packet(out, MTU, &stamp, &marker); due = ring_due(t, MTU))
            frames += out[0];
    return frames;
}

static void test(const char *name)
{
    if (!strcmp(name, "room")) {
        ring_init(&mem, sizeof mem);
        assert(sound_room() == 100 * 128);
        sound_write(pcm, 100 * 128);
        assert(sound_room() == 0);
    } else if (!strcmp(name, "odd_sizes")) { /* pieces that are not whole frames add up */
        ring_init(&mem, sizeof mem);
        for (int i = 0; i < 64; i++)
            sound_write(pcm, 100);
        assert(sound_room() == (100 - 50) * 128);
    } else if (!strcmp(name, "packet")) {
        fill(20);
        assert(ring_due(0, MTU) == 0);      /* nothing is due when the clock starts */
        assert(ring_due(14000, MTU) == 0);  /* 617 samples: not a packet yet */
        assert(ring_due(15000, MTU) == 5);
        assert(ring_packet(out, MTU, &stamp, &marker) == 1 + 5 * 119);
        assert(out[0] == 5 && out[1] == 0x9C && out[1 + 119] == 0x9C && stamp == 0);
        assert(ring_due(30000, MTU) == 5 && ring_packet(out, MTU, &stamp, &marker) && stamp == 5 * 128);
    } else if (!strcmp(name, "small_mtu")) {
        fill(20);
        ring_due(0, 250);
        assert(ring_due(20000, 250) == 2);
        assert(ring_due(20000, 100) == 0);  /* not even one fits */
    } else if (!strcmp(name, "big_mtu")) {
        fill(40);
        ring_due(0, 4000);
        assert(ring_due(90000, 4000) == 15);
    } else if (!strcmp(name, "irregular")) { /* 200 ms in odd steps is 200 ms of sound */
        fill(100);
        uint32_t t = 0;
        int frames = 0;
        for (int i = 0; t < 200000; i++) {
            t += (uint32_t[]){ 700, 13000, 3100, 29000 }[i % 4];
            frames += play(t, t, 1);
        }
        int want = (int)(t * 0.0441 / 128);
        assert(frames <= want && frames >= want - 5);
    } else if (!strcmp(name, "stall")) { /* the radio held the sound back 250 ms: all of it goes out late, nothing is left out */
        fill(100);
        play(0, 0, 1);
        int frames = play(250000, 250000, 1);
        assert(frames >= 80 && frames <= 11025 / 128);
        assert(play(251000, 251000, 1) == 0);
    } else if (!strcmp(name, "late_data")) { /* the network was late: what comes is not sent all at once */
        ring_init(&mem, sizeof mem);
        play(0, 1000000, 10000);
        sound_write(pcm, 100 * 128);
        assert(play(1010000, 1010000, 1) <= 4410 / 128 + 1);
    } else if (!strcmp(name, "pause")) {
        fill(100);
        play(0, 50000, 10000);
        uint32_t at = sound_played();
        ring_rest();
        assert(play(3000000, 3000000, 1) == 0 && sound_played() == at);
    } else if (!strcmp(name, "loudest")) { /* what the report says went out: after the volume, since the last report */
        fill(2);
        assert(ring_loudest() > 9000 && ring_loudest() == 0);
        sound_volume(50);
        pcm[0] = 12000, pcm[1] = -32000;
        sound_write(pcm, 1);
        assert(ring_loudest() == 3000);
        sound_volume(0);
        sound_write(pcm, 128);
        assert(ring_loudest() == 0);
    } else if (!strcmp(name, "drop")) {
        fill(50);
        sound_write(pcm, 60);
        play(0, 50000, 10000);
        sound_drop();
        assert(sound_played() == 0 && sound_room() == 100 * 128);
        sound_write(pcm, 68); /* the 60 are gone too */
        assert(sound_room() == 100 * 128);
    } else if (!strcmp(name, "end")) { /* the last frames leave, in a short packet, and count */
        fill(7);
        assert(play(0, 100000, 10000) == 7 && out[0] == 2);
        assert(sound_played() == 7 * 128);
        assert(play(110000, 200000, 10000) == 0);
    } else if (!strcmp(name, "wrap")) { /* round the ring and past the clock's 32 bits */
        fill(100);
        play(0xFFFF0000u, 0xFFFF0000u + 100000, 10000);
        int room = sound_room();
        assert(room > 0);
        sound_write(pcm, room);
        assert(sound_room() == 0);
        assert(play(100000, 1000000, 10000) == 100 && out[1] == 0x9C);
    } else if (!strcmp(name, "bitpool")) { /* the other side takes less */
        ring_init(&mem, sizeof mem);
        ring_bitpool(35);
        sound_write(pcm, 10 * 128);
        ring_due(0, MTU);
        ring_due(100000, MTU);
        assert(ring_packet(out, MTU, &stamp, &marker) == 1 + 7 * (13 + 2 * 35) && out[3] == 35);
    } else {
        fprintf(stderr, "no test %s\n", name);
        exit(2);
    }
}

int main(int argc, char **argv)
{
    if (argc >= 4 && !strcmp(argv[1], "sbc")) { /* a PCM file through sound_write, the frames to another */
        FILE *in = fopen(argv[2], "rb"), *to = fopen(argv[3], "wb");
        assert(in && to);
        ring_init(&mem, sizeof mem);
        sound_volume(argc > 4 ? atoi(argv[4]) : 100);
        size_t n;
        uint32_t t = 0;
        ring_due(t, MTU);
        do {
            n = fread(pcm, 4, 1000, in);
            sound_write(pcm, (int)n);
            while (ring_due(t += 10000, MTU))
                fwrite(out + 1, 1, (size_t)ring_packet(out, MTU, &stamp, &marker) - 1, to);
        } while (n);
        for (int i = 0; i < 10; i++)
            while (ring_due(t += 10000, MTU))
                fwrite(out + 1, 1, (size_t)ring_packet(out, MTU, &stamp, &marker) - 1, to);
        return fclose(to) != 0;
    }
    test(argc > 1 ? argv[1] : "");
    return 0;
}
