/* See talk.h. The sound is packed (flac.c) while it comes, in the RAM that apps use; the microphone is closed before the
 * sentence goes out. It goes to api.groq.com only, and that server's certificate is checked, because the key goes with it. */
#include <stdio.h>
#include <string.h>

#include "flac.h"
#include "http.h"
#include "os.h"
#include "talk.h"

#define KEY_FILE "/.talk_key"
#define CALL_MS 40000
#define SILENT_MS 30000 /* nobody says anything */
#define EDGE "picoos-7d1f0c52"
#define TAIL "\r\n--" EDGE "--\r\n"

enum { BEFORE = 9, PAST = 60, QUIET = 18, SHORT = 7, LOUD = 60 }; /* in blocks of 50 ms: kept from before the voice; how long the
                                    room is judged by; the pause that ends a sentence; shorter is a click. LOUD: the least a voice is */

static const char form[] =
    "--" EDGE "\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\nwhisper-large-v3-turbo\r\n"
    "--" EDGE "\r\nContent-Disposition: form-data; name=\"language\"\r\n\r\nen\r\n"
    "--" EDGE "\r\nContent-Disposition: form-data; name=\"response_format\"\r\n\r\ntext\r\n"
    "--" EDGE "\r\nContent-Disposition: form-data; name=\"temperature\"\r\n\r\n0\r\n"
    "--" EDGE "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"a.flac\"\r\nContent-Type: audio/flac\r\n\r\n";

static struct talk {
    struct http http;
    char headers[256], key[160], text[400];
    size_t text_len;
    int16_t old[BEFORE][FLAC_BLOCK], block[FLAC_BLOCK];
    int loud[PAST];   /* the last blocks, oldest first */
    int past, seen, blocks, still, floor;
    size_t n, room;   /* of out */
    char mic[16 * 1024] __attribute__((aligned(8)));
    char out[];       /* the request's body */
} *talk;

static void said(const char *why)
{
    term_puts("talk: ");
    term_text(why);
    term_putc('\n');
    term_flush();
}

void talk_key(void)
{
    char key[160];
    int n = term_line("key (not shown): ", key, sizeof key, 1);
    int r = n > 0 ? fs_save(KEY_FILE, key, (size_t)n) : PLAT_OK;
    memset(key, 0, sizeof key);
    if (n)
        said(n == -2 ? "that is too long for a key" : n < 0 ? "stopped" : r == PLAT_OK ? "key saved" : fs_error(r));
}

/* ---- one sentence out of the sound ---- */

static unsigned root(unsigned long long v)
{
    unsigned r = 0;
    for (unsigned bit = 1u << 15; bit; bit >>= 1)
        if ((unsigned long long)(r | bit) * (r | bit) <= v)
            r |= bit;
    return r;
}

static void keep(const int16_t *s)
{
    talk->n += flac_block((uint8_t *)talk->out + talk->n, s, (unsigned)talk->blocks++);
}

static void begin_sentence(void)
{
    memcpy(talk->out, form, sizeof form - 1);
    talk->n = sizeof form - 1;
    flac_start((uint8_t *)talk->out + talk->n);
    talk->n += FLAC_HEAD;
    talk->blocks = talk->still = 0;
}

/* One block of sound. 1: a sentence is over and packed. */
static int heard(const int16_t *s)
{
    unsigned long long sum = 0;
    int near = 0;
    for (int i = 0; i < FLAC_BLOCK; i++)
        sum += (unsigned long long)((int32_t)s[i] * s[i]);
    if (talk->past == PAST)
        memmove(talk->loud, talk->loud + 1, sizeof talk->loud - sizeof talk->loud[0]);
    else
        talk->past++;
    int now = (int)root(sum / FLAC_BLOCK);
    talk->loud[talk->past - 1] = now;
    if (!talk->blocks) {
        int quieter;
        for (int i = 0; i < talk->past; i++) { /* the room: a fifth of the last blocks are quieter */
            quieter = 0;
            for (int j = 0; j < talk->past; j++)
                quieter += talk->loud[j] < talk->loud[i] || (talk->loud[j] == talk->loud[i] && j < i);
            if (quieter == talk->past / 5)
                talk->floor = talk->loud[i];
        }
        memcpy(talk->old[talk->seen++ % BEFORE], s, sizeof talk->old[0]);
    }
    int line = 3 * talk->floor > LOUD ? 3 * talk->floor : LOUD;
    if (!talk->blocks) {
        for (int i = talk->past > 3 ? talk->past - 3 : 0; i < talk->past; i++)
            near += talk->loud[i] > line;
        if (talk->seen < BEFORE || near < 2)
            return 0;
        begin_sentence();
        for (int i = 0; i < BEFORE; i++)
            keep(talk->old[(talk->seen + i) % BEFORE]);
        return 0;
    }
    keep(s);
    talk->still = now > line ? 0 : talk->still + 1;
    int full = talk->n + FLAC_ROOM + sizeof TAIL > talk->room;
    if (talk->still < QUIET && !full)
        return 0;
    if (full || talk->blocks - talk->still - BEFORE + 3 >= SHORT)
        return 1;
    talk->blocks = talk->seen = 0; /* a click or a cough: listen on */
    return 0;
}

static int listen(void)
{
    int have = 0, on = 0, done = 0;
    unsigned since = plat_millis();
    int err = plat_mic_start(talk->mic, sizeof talk->mic);
    if (err != PLAT_OK) {
        said(err == PLAT_ENOENT ? "no headphones are paired (bt sound)" : "needs the Pico");
        return 0;
    }
    said("calling the headphones  esc stops");
    while (!done) {
        int state = plat_mic_state();
        if (term_stop_key(1)) {
            said("stopped");
            break;
        }
        if (state == PLAT_MIC_FAILED || (!on && plat_millis() - since > CALL_MS)) {
            said(on ? "the microphone went away" : "the headphones do not answer");
            break;
        }
        if (state == PLAT_MIC_ON && !on) {
            on = 1;
            since = plat_millis();
            said("speak now");
        }
        if (on && !talk->blocks && plat_millis() - since > SILENT_MS) {
            said("heard nothing");
            break;
        }
        int got = plat_mic_read(talk->block + have, FLAC_BLOCK - have);
        if (!got) {
            plat_sleep(2);
            continue;
        }
        if ((have += got) == FLAC_BLOCK) {
            have = 0;
            done = heard(talk->block);
        }
    }
    plat_mic_stop();
    return done;
}

/* ---- the words for it ---- */

static int answer(struct http *h, const char *s, size_t n)
{
    (void)h;
    size_t room = sizeof talk->text - 1 - talk->text_len;
    n = n < room ? n : room;
    memcpy(talk->text + talk->text_len, s, n);
    talk->text_len += n;
    return 1;
}

static int ask_words(void)
{
    struct http *h = &talk->http;
    memcpy(talk->out + talk->n, TAIL, sizeof TAIL - 1);
    talk->n += sizeof TAIL - 1;
    snprintf(h->url, sizeof h->url, "https://api.groq.com/openai/v1/audio/transcriptions");
    h->roots = link_roots;
    h->nroots = LINK_ROOTS_ASK;
#ifdef ASK_TEST /* a server of the tests; never in what goes on the board */
    if (fs_slurp("/.talk_url", h->url, sizeof h->url - 1) > 0)
        h->roots = NULL;
#endif
    snprintf(talk->headers, sizeof talk->headers,
             "authorization: Bearer %s\r\ncontent-type: multipart/form-data; boundary=" EDGE "\r\n", talk->key);
    h->method = "POST";
    h->headers = talk->headers;
    h->body = talk->out;
    h->body_len = talk->n;
    h->wait_ms = 30000;
    h->data = answer;
    said("finding the words");
    http_net_wait();
    const char *why = http_run(h);
    if (why || h->status != 200) {
        char line[64];
        snprintf(line, sizeof line, "the server said no (%d)", h->status);
        said(why ? why : h->status == 401 ? "the key was not accepted (talk key: type it again)" :
             h->status == 429 ? "the free sentences are used up for now" : line);
        return 0;
    }
    talk->text[talk->text_len] = '\0';
    for (char *p = talk->text; *p; p++) /* it goes to the screen and into a line */
        if ((unsigned char)*p < ' ')
            *p = ' ';
    return 1;
}

int talk_listen(char *words, size_t n)
{
    size_t all;
    talk = plat_lent_all(&all);
    memset(talk, 0, sizeof *talk);
    talk->room = all - sizeof *talk;
    long got = fs_slurp(KEY_FILE, talk->key, sizeof talk->key - 1);
    talk->key[strcspn(talk->key, "\r\n")] = '\0';
    if (got <= 0 || !talk->key[0]) {
        said("no key yet. Make a free one at console.groq.com,\nthen type: talk key");
        return 0;
    }
    int wifi = plat_wifi_state();
    if (wifi != PLAT_ENODEV && wifi != PLAT_WIFI_UP && wifi != PLAT_WIFI_JOINING) {
        said("needs Wi-Fi (wifi NAME)");
        return 0;
    }
    int ok = listen() && ask_words();
    if (ok) {
        const char *text = talk->text + strspn(talk->text, " ");
        ok = *text != '\0';
        if (ok)
            snprintf(words, n, "%s", text);
        else
            said("heard no words");
    }
    memset(talk->key, 0, sizeof talk->key);
    memset(talk->headers, 0, sizeof talk->headers);
    return ok;
}
