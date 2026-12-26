/* sound.h: a song's sound goes out here. The player calls the first part on core 0, the second on core 1. */
#ifndef PICOOS_SOUND_H
#define PICOOS_SOUND_H
#include <stdint.h>

enum { SOUND_NONE,     /* no headphones or speaker paired: `bt sound` in picoos */
       SOUND_LOOKING,  /* connecting */
       SOUND_READY,
       SOUND_GONE };   /* not there or went away; sound_start() tries again */

/* core 0 */
void sound_start(void *mem, int size); /* connects to the paired one; mem: room for what waits (the bigger the longer it can wait for the network) */
int sound_state(void);
const char *sound_name(void);
void sound_play(int on);      /* 0: silence, the link and what waits stay */
void sound_drop(void);        /* a seek or another song: what waits is thrown away, sound_played() starts at 0. Core 1 must not be inside sound_write() */
uint32_t sound_played(void);  /* samples per channel that came out since sound_drop() (44100 = 1 s) */
void sound_poll(void);        /* at least every 10 ms while playing */
void sound_volume(int percent); /* 0..100, applied to what is written from now on */
void sound_stop(void);        /* ends the link properly; before every restart */
void sound_rest(void);        /* silence and the memory given back, the link stays: the next sound_start() is ready at once */

/* core 1 */
int sound_room(void);         /* samples per channel that fit now; a multiple of 128 */
void sound_write(const int16_t *lr, int n); /* 44100 Hz, left right left right; n <= sound_room() */
#endif
