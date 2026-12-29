/* Copied from https://github.com/IFAKA/tiny-spanish-tts (MIT, same owner). */
#pragma GCC diagnostic ignored "-Wsign-compare" /* picoos builds with -Werror */
/* Complete Spanish text-to-speech: UTF-8 text in, 16 kHz samples out. No libraries, integers only. */
typedef unsigned char u8;

/* F1 F2 F3 (x20 Hz), voice level 0-15, noise into filters 0-15, hiss 0-15, length (x4 ms, even, 4-34) */
#ifdef TUNE
#define R(f1,f2,f3,av,an,hn,len) {f1,f2,f3,av,an,hn,len}
u8 VOICE[][7] =
#else
#define R(f1,f2,f3,av,an,hn,len) ((unsigned)(Q1(f1)) << 0 | (unsigned)(f2) << 4 | (unsigned)(Q3(f3)) << 12 | (unsigned)(av) << 16 | (unsigned)(an) << 20 | (unsigned)(hn) << 24 | (unsigned)(((len)-4)/2) << 28)
#define Q1(f) (((f)+2)/4)                       /* F1 in steps of 80 Hz */
#define Q3(f) (((f)<80?0:((f)-76)/8))           /* F3 in steps of 160 Hz from 1600 */
static const unsigned VOICE[] =
#endif
#include "voice.h"

enum { SIL, A, E, I, O, U, P, T, K, CH, B, D, G, F, S, J, M, N, NY, L, R, RR, Y };

static struct { int cur[6], lo[3], band[3], phase, src, last; unsigned noise; } z;
#ifdef TUNE
void tts_reset(void) { __builtin_memset(&z, 0, sizeof z); }
#endif

static short *say(int p, short *o)
{
#ifdef TUNE
    const u8 *v = VOICE[p];
    int t[6] = { v[0], v[1], v[2], v[3], v[4], v[5] }, len = v[6] & ~1;
#else
    unsigned w = VOICE[p];
    int t[6] = { (w >> 0 & 15) * 4, (w >> 4 & 255), (w >> 12 & 15) * 8 + 80, (w >> 16 & 15), (w >> 20 & 15), (w >> 24 & 15) }, len = (w >> 28 & 15) * 2 + 4;
#endif
    /* a stop is silence (or a soft voice bar) and then a short burst */
    int burst = (unsigned)(p - P) <= G - P ? p == CH ? 16 : 5 : len;
    int trill = ((unsigned)(p - R) < 2) * 4;  /* r taps once, rr several times: the voice goes on and off */
    while (len--) {
        for (int k = 0; k < 6; k++) {
            int to = t[k] << 8;
            if ((len >= burst || (len & trill)) && k >= 3) to = k == 3 ? to >> 1 : 0;
            z.cur[k] += (to - z.cur[k]) >> (k < 3 ? 2 : 1);
        }
        for (int n = 0; n < 64; n++) {
            if (++z.phase >= PITCH) z.phase = 0, z.src = z.cur[3];          /* voice pulse with a short decay */
            z.src >>= 1;
            z.noise += z.noise * z.noise | 5;
            int white = (int)z.noise >> 21;
            int in = z.src + (white * (z.cur[4] >> 4) >> 8), out = 0;
            for (int k = 0; k < 3; k++) {
                int f = z.cur[k] >> 1;
                z.lo[k] += f * z.band[k] >> 14;
                z.band[k] += f * (in - z.lo[k] - (z.band[k] >> 3)) >> 14;
                out = z.band[k] - (out >> 1);                         /* F3 - F2/2 + F1/4, louder F1 below */
            }
            out += (white - z.last) * (z.cur[5] >> 4) >> 7;             /* hiss */
            z.last = white;
            *o++ = out * 2;
        }
    }
    return o;
}

/* next letter in lower case; accents dropped, ñ is '{', ü is w */
static int get(const u8 **s)
{
    int c = *(*s)++;
    if (c != 0xC3) return c | 32;
    c = *(*s)++ & 31;                       /* á1 é9 í13 ó19 ú26 ü28 ñ17 */
    return c == 17 ? '{' : c == 28 ? 'w' : "aeiou"[c / 6];      /* ü is sounded: w */
}

short *tts(const char *text, short *o)
{
    static const u8 sound[27] = { A,B,K,D,E,F,G,SIL,I,J,K,L,M,N,O,P,K,R,S,T,U,B,U,S,I,S,NY };
    const u8 *s = (const u8 *)text;
    int prev = 0;
    while (*s) {
        int c = get(&s);
        if (c - 'a' > 26u) { prev = c; if (c > ' ' && c < 'a') o = say(SIL, o); continue; }   /* also skips ¿ ¡ */   /* punctuation: a pause */
        const u8 *t = s;
        int d = get(&t), p = sound[c - 'a'], front = d == 'e' || d == 'i';
        if (c == 'c') { if (d == 'h') p = CH, s = t; else if (front) p = S; }
        else if (c == 'l') { if (d == 'l') p = Y, s = t; }
        else if (c == 'r') { if (d == 'r') p = RR, s = t; if (prev - 'a' > 26u || prev == 'l' || prev == 'n' || prev == 's') p = RR; }
        else if (c == 'x' && prev - 'a' <= 26u) o = say(K, o);            /* x = k s, but s at the start of a word */
        else if (c == 'y') { if ((unsigned)(d - 'a') < 21 && 0x104111 >> (d - 'a') & 1) p = Y; }   /* ya = lla */
        else if (c == 'q' && *s) s = t;
        else if (c == 'g') { if (front) p = J; else if (d == 'u') { const u8 *g = t; int e = get(&t); if (e == 'e' || e == 'i') s = g; } }
        
        
        if (p) o = say(p, o);
        prev = c;
    }
    return o;
}
