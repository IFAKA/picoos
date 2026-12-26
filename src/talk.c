/* See talk.h. All of it lives in the lent RAM, and the microphone is closed before the action runs. The net knows which
 * action was meant, not the words: "alarm", but not for when. */
#include <stdio.h>
#include <string.h>

#include "hear.h"
#include "os.h"
#include "talk.h"

#define CALL_MS 40000
#define SILENT_MS 30000 /* nobody says anything */

struct talk {
    struct voice voice;
    struct hear hear;
    int16_t block[HEAR_BLOCK];
    char mic[] __attribute__((aligned(8))); /* the rest: sound that waits */
};
_Static_assert(sizeof(struct talk) + 32 * 1024 <= PLAT_LENT, "too little is left for the microphone");

/* 1: the action's name is in `action`; 0: say it again. */
static int understood(struct talk *t, const uint8_t *net, char *action, size_t n)
{
    struct voice_answer a;
    char name[24], line[80];
    int len;
    term_puts("talk: thinking\n");
    term_flush();
    if (voice_end(&t->voice, net, &a))
        return 0;
    const char *label = voice_label(net, a.best[0], &len);
    snprintf(name, sizeof name, "%.*s", len, label);
    int none = !strcmp(name, "none"), percent = (int)(a.p[0] * 100 + 0.5f);
    if (a.sure && !none) {
        snprintf(line, sizeof line, "talk: %s (%d%%)\n", name, percent);
        term_puts(line);
        snprintf(action, n, "%s", name);
        return 1;
    }
    if (none)
        snprintf(line, sizeof line, "talk: no command heard. Say it again\n");
    else
        snprintf(line, sizeof line, "talk: maybe %s (%d%%). Say it again\n", name, percent);
    term_puts(line);
    return 0;
}

int talk_listen(char *action, size_t n)
{
    struct talk *t = plat_lent();
    const uint8_t *net = plat_voice_net();
    int have = 0, on = 0, done = 0;
    unsigned since = plat_millis();
    if (!net) {
        term_puts("talk: the voice part is not on the board (picoos install)\n");
        return 0;
    }
    memset(t, 0, sizeof *t);
    int err = plat_mic_start(t->mic, PLAT_LENT - sizeof *t);
    if (err != PLAT_OK) {
        term_puts(err == PLAT_ENOENT ? "talk: no headphones are paired (bt sound)\n" : "talk: needs the Pico\n");
        return 0;
    }
    term_puts("talk: calling the headphones  esc stops\n");
    term_flush();
    while (!done) {
        int state = plat_mic_state();
        if (term_stop_key(1)) {
            term_puts("talk: stopped\n");
            break;
        }
        if (state == PLAT_MIC_FAILED || (!on && plat_millis() - since > CALL_MS)) {
            term_puts(on ? "talk: the microphone went away\n" : "talk: the headphones do not answer\n");
            break;
        }
        if (state == PLAT_MIC_ON && !on) {
            on = 1;
            since = plat_millis();
            term_puts("talk: speak now\n");
            term_flush();
        }
        if (on && !t->hear.now && plat_millis() - since > SILENT_MS) {
            term_puts("talk: heard nothing\n");
            break;
        }
        int got = plat_mic_read(t->block + have, HEAR_BLOCK - have);
        if (!got) {
            plat_sleep(2);
            continue;
        }
        have += got;
        if (have < HEAR_BLOCK)
            continue;
        have = 0;
        if (!hear_add(&t->hear, &t->voice, t->block))
            continue;
        done = understood(t, net, action, n);
        since = plat_millis();
        if (!done)
            term_flush();
    }
    plat_mic_stop();
    return done;
}
