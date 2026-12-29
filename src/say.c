/* `say TEXT`: Spanish speech (tts.c) on the headphones `bt sound` saved, else on the Mac on the cable (kbd.py plays it). */
#include <string.h>

#include "os.h"
#include "sound.h"

short *tts(const char *text, short *out);

/* letters in one call of tts(), x counts two; one gives at most 1920 samples */
#define PIECE 10
#define WAVE (PIECE * 1920)
#define RING (24 * 1024)
#define BLOCK 128

struct lent {
    short wave[WAVE];          /* 16 kHz, of one piece */
    int16_t out[BLOCK * 2];    /* 44100 Hz stereo, on its way to the headphones */
    uint32_t ring[RING / 4];
};
_Static_assert(sizeof(struct lent) <= PLAT_LENT, "say needs more than is lent");

static struct {
    int n, at, last;           /* in `out`; the time to the next sample out (1/441 of one in); the last one in */
    uint32_t written;
} to;

/* Where to end the next piece so that tts() on the parts gives what it gives on the whole: behind a vowel that no pair of
 * letters ends in (not u, e.g. qu gu), and not before r or x, which sound by what was before them. */
static size_t piece(const char *s)
{
    size_t i = 0, cut = 0;
    for (int weight = 0; s[i] && s[i] != ' ';) {
        unsigned char c = (unsigned char)s[i], d = (unsigned char)s[i + 1];
        size_t len = c == 0xC3 && d ? 2 : 1;
        weight += (c | 32) == 'x' ? 2 : 1;
        if (weight > PIECE)
            return cut ? cut : i;
        i += len;
        int vowel = len == 1 ? strchr("aeio", c | 32) != NULL : strchr("\x01\x09\x0d\x13", d & 31) != NULL && (d & 31);
        if (vowel && (s[i] | 32) != 'r' && (s[i] | 32) != 'x')
            cut = i;
    }
    while (s[i] == ' ')
        i++;
    return i;
}

static int block(struct lent *m) /* 0: the headphones are gone, or stop was asked */
{
    while (sound_room() < BLOCK) {
        if (sound_state() != SOUND_READY || term_stop_key(0))
            return 0;
        sound_poll();
        plat_sleep(2);
    }
    sound_write(m->out, BLOCK);
    sound_poll();
    to.written += BLOCK;
    to.n = 0;
    return 1;
}

static int put(struct lent *m, int v)
{
    m->out[2 * to.n] = m->out[2 * to.n + 1] = (int16_t)v;
    return ++to.n < BLOCK || block(m);
}

static int to_ears(struct lent *m, const short *in, size_t n) /* 16000 -> 44100 Hz, straight lines between */
{
    for (size_t i = 0; i < n; i++) {
        for (to.at += 441; to.at >= 160;) {
            to.at -= 160;
            if (!put(m, in[i] - (in[i] - to.last) * to.at / 441))
                return 0;
        }
        to.last = in[i];
    }
    return 1;
}

static int silence(struct lent *m, int n)
{
    while (n-- > 0)
        if (!put(m, 0))
            return 0;
    return 1;
}

/* 1: ready, 0: no headphones to be had, -1: stop was asked */
static int ears_open(struct lent *m)
{
    char name[32] = "";
    if (plat_bt_sound_state(name, sizeof name) < 0 || !name[0])
        return 0;
    sound_start(m->ring, RING);
    while (sound_state() == SOUND_LOOKING) {
        if (term_stop_key(0)) {
            sound_stop();
            return -1;
        }
        sound_poll();
        plat_sleep(10);
    }
    if (sound_state() != SOUND_READY) {
        sound_stop();
        return 0;
    }
    memset(&to, 0, sizeof to);
    sound_drop();
    sound_volume(50);
    sound_play(1);
    return 1;
}

/* the samples in base64, short enough each that kbd.py finds them whole */
static void to_mac(const short *wave, size_t n)
{
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *p = (const unsigned char *)wave;
    for (size_t left = 2 * n; left;) {
        char line[280] = "\x1b]7777;say;";
        size_t at = strlen(line), take = left < 192 ? left : 192;
        for (size_t i = 0; i < take; i += 3) {
            size_t k = take - i < 3 ? take - i : 3;
            unsigned v = (unsigned)p[i] << 16 | (k > 1 ? (unsigned)p[i + 1] << 8 : 0) | (k > 2 ? p[i + 2] : 0u);
            line[at++] = digits[v >> 18];
            line[at++] = digits[v >> 12 & 63];
            line[at++] = k > 1 ? digits[v >> 6 & 63] : '=';
            line[at++] = k > 2 ? digits[v & 63] : '=';
        }
        line[at++] = '\x07';
        plat_usb_write(line, at);
        p += take;
        left -= take;
    }
}

void say_cmd(const char *text)
{
    text += strspn(text, " ");
    if (!*text) {
        term_puts("usage: say TEXT\n");
        return;
    }
    struct lent *m = plat_lent();
    int ears = ears_open(m);
    if (ears < 0)
        return;
    /* "say;" with nothing forgets what a stopped one left, "said" plays */
    if (!ears && !plat_usb_write("\x1b]7777;say;\x07", 12)) {
        term_puts("say: nowhere to play (bt sound, or picoos on a Mac)\n");
        return;
    }
    int ok = !ears || silence(m, 13230); /* 0.3 s: headphones swallow the start */
    while (ok && *text) {
        char part[2 * PIECE + 1];
        size_t n = piece(text), letters = n;
        while (letters && text[letters - 1] == ' ')
            letters--;
        if (letters > 2 * PIECE)
            letters = 2 * PIECE;
        memcpy(part, text, letters);
        part[letters] = '\0';
        text += n;
        size_t samples = (size_t)(tts(part, m->wave) - m->wave);
        if (ears)
            ok = to_ears(m, m->wave, samples);
        else
            to_mac(m->wave, samples);
        if (term_stop_key(0))
            ok = 0;
    }
    if (!ears) {
        if (ok)
            plat_usb_write("\x1b]7777;said\x07", 12);
        return;
    }
    if (ok && silence(m, 13230)) {
        uint32_t end = to.written;
        for (unsigned start = plat_millis(), most = end / 44 + 3000;
             sound_played() < end && sound_state() == SOUND_READY && plat_millis() - start < most && !term_stop_key(0);) {
            sound_poll();
            plat_sleep(2);
        }
    }
    sound_play(0);
    sound_stop(); /* what waits stands in lent memory */
}
