/* See words.h. A sentence becomes words, the words are cut into orders, and each order gives one line. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nl.h"
#include "words.h"

#define COUNT(a) (sizeof(a) / sizeof *(a))
#define DAY 86400LL
enum { MAX = 512, WORDS = 64 };

static struct {
    char text[MAX], low[MAX], part[MAX]; /* as typed; small letters with the slips mended; a part of it, for nl */
    struct {
        short at, low, len;              /* in text; in low, and its length there */
        char stop, used;                 /* a , ; ? or . stood behind it; it is already in the line */
    } w[WORDS];
    int n;
    struct words_about *about;
} t;

size_t words_ram(void)
{
    return sizeof t;
}

/* s after the phrase, if it starts with it as whole words, else NULL. */
static const char *skip(const char *s, const char *phrase)
{
    size_t n = strlen(phrase);
    if (strncmp(s, phrase, n) || (s[n] && s[n] != ' '))
        return NULL;
    return s + n + strspn(s + n, " ");
}

/* Adds words to a command line, without the characters it would read. */
static size_t add_words(char *line, size_t n, size_t size, const char *s, size_t len)
{
    if (len && n + 1 < size)
        line[n++] = ' ';
    for (; len-- && n + 1 < size; s++)
        if (!strchr("'\"\\>|", *s))
            line[n++] = *s;
    line[n] = '\0';
    return n;
}

static const char *skip_any(const char *s, const char *const *list, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const char *r = skip(s, list[i]);
        if (r)
            return r;
    }
    return NULL;
}

static const char *next_word(const char *s)
{
    s += strcspn(s, " ");
    return s + strspn(s, " ");
}

enum { NONE, VIDEO, SONG, ALBUM, ARTIST, PLAYLIST, PICTURE };
static const char *const commands[] = { "", "yt", "music", "music album", "music artist", "music playlist", "pins" };

/* `want`: what the sentence is about if it does not say ("some queen please"). */
static int media_line(const char *sentence, int want, char *line, size_t size)
{
    static const char *const polite[] = { "please", "hey", "ok", "okay", "can you", "could you", "would you", "i want to", "i wanna",
                                          "i'd like to", "i would like to", "let me", "let's", "open youtube and", "go to youtube and" };
    static const char *const players[] = { "play me", "play stuff by", "play", "listen to", "hear", "put on", "put", "start", "stream", "throw on", "blast" };
    static const char *const finders[] = { "search for", "search", "find me", "find", "look for", "look up", "show me", "show", "give me",
                                           "get me", "open", "see", "look at", "search youtube for", "google", "display", "youtube", "gimme", "gimme some", "i need", "check out", "browse" };
    static const char *const small[] = { "a", "an", "the", "some", "any", "me", "for", "more", "my", "to", "one", "few" };
    static const char *const joins[] = { "about", "of", "on", "from", "by", "for", "called", "named", "that is called" };
    static const char *const mine[] = { "my", "note", "notes", "file", "files", "folder", "folders" };
    static const struct {
        const char *words;
        int kind;
    } places[] = { { "youtube music", SONG }, { "youtube", VIDEO }, { "spotify", SONG }, { "pinterest", PICTURE } };
    static const struct {
        const char *word;
        int kind, loose; /* loose: also the first word of a title, so it needs "the" before or "of" after */
    } kinds[] = { { "music video", VIDEO, 0 }, { "music videos", VIDEO, 0 }, { "video", VIDEO, 1 }, { "videos", VIDEO, 0 },
                  { "clip", VIDEO, 1 }, { "clips", VIDEO, 0 }, { "song", SONG, 0 }, { "songs", SONG, 0 }, { "track", SONG, 0 },
                  { "music", SONG, 1 }, { "album", ALBUM, 0 }, { "albums", ALBUM, 0 }, { "artist", ARTIST, 0 }, { "singer", ARTIST, 0 },
                  { "band", ARTIST, 1 }, { "playlist", PLAYLIST, 0 }, { "playlists", PLAYLIST, 0 }, { "picture", PICTURE, 1 },
                  { "pictures", PICTURE, 0 }, { "pics", PICTURE, 0 }, { "pic", PICTURE, 0 }, { "photo", PICTURE, 1 }, { "photos", PICTURE, 0 }, { "image", PICTURE, 1 }, { "images", PICTURE, 0 } };
    char text[MAX];
    int kind = NONE, place = NONE, play = 0, article = 0;
    size_t len = 0;
    for (; sentence[len] && len + 1 < sizeof text; len++)
        text[len] = (char)tolower((unsigned char)sentence[len]);
    text[len] = '\0';
    const char *s = text, *r;
    while ((r = skip_any(s, polite, COUNT(polite)))) {
        if (strstr(s, "youtube and") && strstr(s, "youtube and") < r)
            place = VIDEO;
        s = r;
    }
    for (;;) { /* what may come at the end */
        char *end = text + strlen(text);
        while (end > s && end[-1] == ' ')
            *--end = '\0';
        size_t n = (size_t)(end - s);
        if (n > 7 && !strcmp(end - 7, " please")) {
            end[-7] = '\0';
            continue;
        }
        size_t i = 0;
        for (; i < COUNT(places); i++) {
            size_t w = strlen(places[i].words);
            if (n > w + 4 && !strcmp(end - w, places[i].words) && (!strncmp(end - w - 4, " on ", 4) || !strncmp(end - w - 4, " in ", 4)))
                break;
        }
        if (i == COUNT(places))
            break;
        place = places[i].kind;
        end[-(int)strlen(places[i].words) - 4] = '\0';
    }
    if ((r = skip_any(s, players, COUNT(players)))) {
        play = 1;
    } else if ((r = skip(s, "watch"))) {
        play = 1;
        place = place ? place : VIDEO;
    } else if (!(r = skip_any(s, finders, COUNT(finders)))) {
        if (!want)
            return 0;
        r = s;
    }
    if (want == PICTURE)
        place = PICTURE;
    s = r;
    if (!*s)
        return 0;
    r = skip(s, "on");
    for (size_t i = 0; i < COUNT(places); i++) { /* "search youtube for", "open youtube" */
        const char *a = skip(r ? r : s, places[i].words);
        if (a && (!*a || skip(a, "for"))) {
            place = places[i].kind;
            s = *a ? skip(a, "for") : a;
            break;
        }
    }
    while ((r = skip_any(s, small, COUNT(small))) && *r) {
        article = 1;
        s = r;
    }
    if ((r = skip(s, "something by")) || (r = skip(s, "anything by")) || (r = skip(s, "stuff by")) || (r = skip(s, "everything by")) || (r = skip(s, "all by")) || (r = skip(s, "things by")) || (r = skip(s, "something from")) || (r = skip(s, "anything from"))) {
        s = r;
        kind = SONG;
        static const char *const who[] = { "the artist", "artist", "the singer", "the band" };
        if ((r = skip_any(s, who, COUNT(who))))
            s = r, kind = ARTIST;
    }
    for (const char *w = s; *w && !place && !play; w = next_word(w))
        if (skip(w, "trailer")) /* "the trailer of dune": searched whole */
            place = VIDEO;
    const char *at = s, *after = NULL;
    for (const char *w = s; !kind && *w; w = next_word(w))
        for (size_t i = 0; i < COUNT(kinds) && !kind; i++) {
            after = skip(w, kinds[i].word);
            if (after && kinds[i].kind == SONG) { /* "music of the artist bob marley" */
                const char *of = skip_any(after, joins, COUNT(joins)), *the = of ? skip(of, "the") : skip(after, "the");
                static const char *const finer[] = { "artist", "singer", "band", "album", "playlist" };
                if (skip_any(the ? the : of ? of : after, finer, COUNT(finer))) {
                    s = w = the ? the : of ? of : after;
                    i = (size_t)-1; /* look at that word instead */
                    continue;
                }
            }
            if (!after || (kinds[i].loose && w == s && *after && !article && !skip_any(after, joins, COUNT(joins))))
                continue;
            if (kinds[i].loose && w != s && *after && !skip_any(after, joins, COUNT(joins)))
                continue;
            kind = kinds[i].kind;
            at = w;
        }
    if (!play) {
        if (!kind && !place && !want)
            return 0;
        for (const char *w = s; *w && !place && !want; w = next_word(w))
            if (skip_any(w, mine, COUNT(mine)))
                return 0; /* one's own files, not the web */
    }
    size_t n = (size_t)snprintf(line, size, "%s", commands[place == PICTURE || (place && (!kind || (place == VIDEO && kind != PLAYLIST))) ? place : kind ? kind : want ? want : SONG]);
    size_t before = kind && after ? (size_t)(at - s) : 0;
    if (kind && after) {
        r = skip_any(after, joins, COUNT(joins));
        if (kind == SONG && before) { /* "rock songs from the 80s" is searched whole */
            before = 0;
        } else {
            if (before)
                n = add_words(line, n, size, s, before - 1);
            if (r && kind == PLAYLIST && skip(r, "the"))
                r = skip(r, "the");
            s = !r || (before && !skip(after, "about") && !skip(after, "of") && !skip(after, "on")) ? after : r;
        }
    }
    add_words(line, n, size, s, strlen(s));
    return 1;
}

static int number_word(const char *w, size_t n) /* its value, or -1 */
{
    static const char *const names[] = { "zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
                                         "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen",
                                         "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety", "hundred", "thousand" };
    for (int i = 0; i < (int)COUNT(names); i++)
        if (strlen(names[i]) == n && !strncmp(w, names[i], n))
            return i < 20 ? i : i < 28 ? (i - 18) * 10 : i == 28 ? 100 : 1000;
    return -1;
}


/* ---- words ---- */

/* One slip of the finger apart. */
static int near(const char *a, size_t n, const char *b, size_t m)
{
    size_t i = 0, k = 0;
    if (n > m + 1 || m > n + 1)
        return 0;
    while (i < n && i < m && a[i] == b[i])
        i++;
    while (k < n - i && k < m - i && a[n - 1 - k] == b[m - 1 - k])
        k++;
    return (n - i - k <= 1 && m - i - k <= 1) || (n == m && n - i - k == 2 && a[i] == b[i + 1] && a[i + 1] == b[i]);
}

/* "serach" -> "search": a word that nl never met and that is one slip away from one it knows (the more usual ones stand first). */
static size_t mend(char *w, size_t n)
{
    size_t letters = 0;
    while (w[letters] >= 'a' && w[letters] <= 'z')
        letters++;
    if (letters != n || n < 3 || n > 14)
        return n;
    const char *found = NULL;
    int swapped = 0;
    for (int known = 0; known < 2; known++)
        for (const char *p = known ? nl_known : nl_words; *p; p += *p == ' ') {
            const char *w0 = p;
            size_t m = strcspn(p, " ");
            p += m;
            if (m == n && !memcmp(w0, w, n))
                return n;
            int swap = m == n;
            for (size_t i = 0; swap && i < n; i++)
                swap = memchr(w0, w[i], n) != NULL;
            for (size_t i = 1; !swap && m == n + 1 && i < m; i++) /* "writen": one of two equal letters */
                swap = w0[i] == w0[i - 1] && !memcmp(w0, w, i) && !strncmp(w0 + i + 1, w + i, n - i);
            if (known || (found && (swapped || !swap)) || m < 3 || !near(w, n, w0, m))
                continue;
            if (n < 5 && !(m == n ? w0[0] == w[0] || w0[1] == w[0] : m > n && w0[0] == w[0] && w0[n] == w[n - 1])) /* a short one: swapped, or a letter is missing inside */
                continue;
            if (n < 5 && m == n && !(n == 4 && w0[0] == w[0] && w0[3] == w[3])) { /* swapped only, not changed */
                int have = 0;
                for (size_t i = 0; i < n; i++)
                    have += memchr(w0, w[i], n) != NULL;
                if (have != (int)n)
                    continue;
            }
            found = w0;
            swapped = swap;
        }
    if (!found)
        return n;
    n = strcspn(found, " ");
    memcpy(w, found, n);
    w[n] = '\0';
    return n;
}

static int kind_of(const char *name, size_t n, char *real, int loose);

static void take_apart(const char *s)
{
    size_t n = 0, k = 0;
    char real[WORDS_KEEP];
    t.n = 0;
    while (*s && t.n < WORDS && n + 2 < MAX && k + 18 < MAX) {
        s += strspn(s, " \t\"`");
        size_t len = strcspn(s, " \t\"`"), typed = len;
        char stop = 0;
        while (len && strchr(",;:?!.)", s[len - 1]) && !(len == 2 && s[0] == '.' && s[1] == '.'))
            if (s[len - 1] == ')' && strpbrk(s, "0123456789") && strpbrk(s, "0123456789") < s + len)
                break;
            else
                stop = s[--len] == '!' ? '.' : s[len] == ':' ? 0 : s[len];
        while (len > 1 && *s == '(' && !isdigit((unsigned char)s[1]) && s[1] != '(')
            s++, len--, typed--;
        if (!len) {
            if (stop && t.n)
                t.w[t.n - 1].stop = stop;
            s += typed;
            continue;
        }
        size_t dash = strcspn(s, "-"); /* 10-minute, twenty-five */
        if (dash && dash + 1 < len && isalpha((unsigned char)s[dash + 1]) && (strspn(s, "0123456789") == dash || number_word(s, dash) > 0)) {
            len = dash;
            typed = dash + 1;
            stop = 0;
        }
        if (n + len + 2 >= MAX || k + len + 18 >= MAX)
            break;
        t.w[t.n].at = (short)n;
        t.w[t.n].low = (short)k;
        t.w[t.n].stop = stop;
        t.w[t.n].used = 0;
        for (size_t i = 0; i < len; i++) {
            t.text[n + i] = s[i];
            t.low[k + i] = (char)tolower((unsigned char)s[i]);
        }
        t.text[n + len] = t.low[k + len] = '\0';
        size_t mended = kind_of(t.text + n, len, real, 0) ? len : mend(t.low + k, len);
        t.w[t.n++].len = (short)mended;
        n += len + 1;
        k += mended + 1;
        s += typed;
    }
}

static const char *low(int i) { return t.low + t.w[i].low; }

/* How many words from i on are one of the phrases ("set|put on|make"), 0: none. */
static int is(int i, int e, const char *phrases) /* the longest of them */
{
    int most = 0;
    while (*phrases) {
        int k = i;
        const char *p = phrases;
        for (; k < e; k++) {
            size_t n = strcspn(p, " |"), len = (size_t)t.w[k].len;
            if (!((n == len && !memcmp(p, low(k), n)) || (n > 5 && len > 4 && near(p, n, low(k), len))))
                break;
            p += n;
            if (*p != ' ') {
                most = k + 1 - i > most ? k + 1 - i : most;
                break;
            }
            p++;
        }
        phrases += strcspn(phrases, "|");
        phrases += *phrases == '|';
    }
    return most;
}

static int has(int b, int e, const char *phrases) /* where, or -1 */
{
    for (int i = b; i < e; i++)
        if (is(i, e, phrases))
            return i;
    return -1;
}

static void peel(int *b, int e, const char *phrases)
{
    for (int k = 1; k && *b < e;)
        if (t.w[*b].used)
            ++*b;
        else
            *b += k = is(*b, e, phrases);
}

static void peel_end(int b, int *e, const char *phrases)
{
    for (int again = 1; again && *e > b;) {
        again = 0;
        if (t.w[*e - 1].used) {
            --*e;
            again = 1;
            continue;
        }
        for (int k = 4; k && !again; k--)
            if (*e - k >= b && is(*e - k, *e, phrases) == k) {
                *e -= k;
                again = 1;
            }
    }
}

static void use(int b, int n)
{
    while (n-- > 0)
        t.w[b++].used = 1;
}

/* The words b..e that are not used yet, as typed, without what the command line would read. */
static size_t join(char *to, size_t size, int b, int e, int small)
{
    size_t n = 0;
    for (; b < e; b++) {
        if (t.w[b].used)
            continue;
        if (n && n + 1 < size)
            to[n++] = ' ';
        for (const char *s = t.text + t.w[b].at; *s && n + 1 < size; s++)
            if (!strchr("'\\>|", *s) || (*s == '\'' && s > t.text + t.w[b].at && isalnum((unsigned char)s[-1]) && isalpha((unsigned char)s[1])))
                to[n++] = small ? (char)tolower((unsigned char)*s) : *s;
    }
    to[n] = '\0';
    return n;
}

static const char polite[] = "yo|bro|dude|man|lemme|i wanna|wanna|gotta|i gotta|gonna|real quick|btw|kindly|oh|ah|um|please to|please|pls|plz|hey|hi|hello|ok|okay|pico|picoos|can you|could you|would you|will you|can u|can i|could i|"
                             "i want you to|i want to|i want|i wanna|want to|i'd like to|i would like to|i like to|i need you to|i need to|i need|i have to|"
                             "you must|let me|let's|lets|go ahead and|now|just|then|and|also|after that|after|afterwards|next|so|well|first|finally|"
                             "if it works|if that works|if so|if yes|if it answers|if it responds|if it is up|if it's up|if its up|if it does|help me to|help me|quickly|quick|maybe|you|to";
static const char polite_end[] = "from now|from today|instead|save it|save it in notes|in notes|in my notes|from now on|again|real quick|bro|dude|man|asap|please|pls|plz|thanks|thank you|for me|now|right now|ok|okay|if you can|will you|too|also|if possible|quickly|and|then|so i can";

/* ---- numbers, times, dates ---- */

/* The number that starts at word i: how many words it takes, 0 none. */
static int number(int i, int e, int *value)
{
    int sum = -1, room = 0, b = i;
    size_t digits = i < e ? strspn(low(i), "0123456789") : 0;
    if (digits && digits < 8 && digits == (size_t)t.w[i].len) {
        *value = atoi(low(i));
        return 1;
    }
    for (; i < e; i++) {
        int v = number_word(low(i), (size_t)t.w[i].len);
        if (v >= 100 && sum > 0) {
            sum *= v;
            room = 100;
        } else if (sum < 0 && v >= 0) {
            sum = v;
            room = v >= 100 ? 100 : v >= 20 ? 10 : 0;
        } else if (v > 0 && v < room) {
            sum += v;
            room = v >= 20 ? 10 : 0;
        } else if (room == 100 && is(i, e, "and") && i + 1 < e && number_word(low(i + 1), (size_t)t.w[i + 1].len) > 0) {
            continue;
        } else {
            break;
        }
    }
    *value = sum;
    return sum >= 0 ? i - b : 0;
}

static int unit_of(const char *s) /* seconds */
{
    static const struct { const char *name; int secs; } units[] = {
        { "s", 1 }, { "sec", 1 }, { "secs", 1 }, { "second", 1 }, { "seconds", 1 }, { "m", 60 }, { "min", 60 }, { "mins", 60 }, { "minute", 60 },
        { "minutes", 60 }, { "minuts", 60 }, { "h", 3600 }, { "hr", 3600 }, { "hrs", 3600 }, { "hour", 3600 }, { "hours", 3600 } };
    for (size_t i = 0; i < COUNT(units); i++)
        if (!strcmp(s, units[i].name))
            return units[i].secs;
    return strlen(s) > 4 && near(s, strlen(s), "minutes", 7) ? 60 : 0;
}

/* "an hour and a half", "1h30m", "90 seconds" from word i on: its words, 0 none. */
static int span(int i, int e, long *secs)
{
    int b = i, k, v, unit = 0;
    *secs = 0;
    if ((k = is(i, e, "half an hour|half hour|half a hour"))) {
        *secs = 1800;
        return k;
    }
    if ((k = is(i, e, "a quarter of an hour|quarter of an hour|quarter of hour"))) {
        *secs = 900;
        return k;
    }
    if ((k = is(i, e, "half a minute"))) {
        *secs = 30;
        return k;
    }
    while (i < e) {
        int from = i, half = 0;
        if (*secs && is(i, e, "and"))
            i++;
        if (unit && (k = is(i, e, "a half|half"))) {
            *secs += unit / 2;
            i += k;
            break;
        }
        const char *s = low(i);
        if (isdigit((unsigned char)*s) && !isdigit((unsigned char)s[t.w[i].len - 1])) { /* 1h30m */
            long sum = 0;
            while (isdigit((unsigned char)*s)) {
                char name[8];
                long n = strtol(s, (char **)(void *)&s, 10);
                size_t len = strspn(s, "abcdefghijklmnopqrstuvwxyz");
                snprintf(name, sizeof name, "%.*s", (int)(len < 7 ? len : 7), s);
                unit = unit_of(name);
                if (!unit || n > 100000)
                    return from - b;
                sum += n * unit;
                s += len;
            }
            if (*s)
                return from - b;
            *secs += sum;
            i++;
            continue;
        }
        if ((k = is(i, e, "a couple of|couple of")))
            v = 2;
        else if (!(k = number(i, e, &v)) && (k = is(i, e, "a|an|one")))
            v = 1;
        i += k;
        if (k && is(i, e, "and a half")) {
            half = 1;
            i += 3;
        }
        if (!k || i >= e || !(unit = unit_of(low(i))) || v > 100000)
            return from - b;
        *secs += (long)v * unit + (half ? unit / 2 : 0);
        i++;
    }
    return i - b;
}

static int find_span(int b, int e, long *secs) /* marks it */
{
    for (int i = b; i < e; i++) {
        int n = span(i, e, secs);
        if (n && *secs > 0) {
            use(i, n);
            if (i > b && is(i - 1, e, "in|for|of|after|within|to|lasting|and"))
                use(i - 1, 1);
            return 1;
        }
    }
    return 0;
}

struct when { int h, m, daily, days, tomorrow; }; /* h -1: no time; days since 1970, or -1 */

static long days_from(int y, int m, int d)
{
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400, doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return era * 146097L + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static void date_of(long days, int *y, int *m, int *d)
{
    days += 719468;
    long era = days / 146097;
    int doe = (int)(days - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)(yoe + era * 400) + (*m <= 2);
}

static int month(int i, int e)
{
    static const char *const names[] = { "january|jan", "february|feb", "march|mar", "april|apr", "may", "june|jun", "july|jul", "august|aug",
                                         "september|sep|sept", "october|oct", "november|nov", "december|dec" };
    for (int m = 0; m < 12; m++)
        if (is(i, e, names[m]))
            return m + 1;
    return 0;
}

static int day_number(int i, int e, int *d) /* 5, 5th, fifth: words */
{
    static const char *const names[] = { "first", "second", "third", "fourth", "fifth", "sixth", "seventh", "eighth", "ninth", "tenth" };
    if (i >= e)
        return 0;
    size_t n = strspn(low(i), "0123456789");
    if (n && n < 3 && (!low(i)[n] || !strcmp(low(i) + n, "st") || !strcmp(low(i) + n, "nd") || !strcmp(low(i) + n, "rd") || !strcmp(low(i) + n, "th"))) {
        *d = atoi(low(i));
        return *d > 0 && *d < 32;
    }
    for (int k = 0; k < 10; k++)
        if (is(i, e, names[k])) {
            *d = k + 1;
            return 1;
        }
    return 0;
}

static void find_date(int b, int e, struct when *w)
{
    static const char *const weekdays[] = { "thursday|thursdays|thu", "friday|fridays|fri", "saturday|saturdays|sat", "sunday|sundays|sun", "monday|mondays|mon",
                                            "tuesday|tuesdays|tue", "wednesday|wednesdays|wed" };
    long today = (long)(t.about->now / DAY);
    int y, m, d, k, n = 0, i;
    w->days = -1;
    date_of(today, &y, &m, &d);
    for (i = b; i < e && !n; i++) {
        int a, c, f;
        if (t.w[i].used)
            continue;
        if (sscanf(low(i), "%4d-%2d-%2d", &a, &c, &f) == 3 && a > 2000 && c > 0 && c < 13) {
            w->days = (int)days_from(a, c, f);
            n = 1;
        } else if (sscanf(low(i), "%2d/%2d", &f, &c) == 2 && c > 0 && c < 13 && f > 0 && f < 32) {
            w->days = (int)days_from(y, c, f);
            n = 1;
        } else if ((n = is(i, e, "the day after tomorrow|day after tomorrow"))) {
            w->days = (int)today + 2;
        } else if ((n = is(i, e, "tomorrow|tomorow|tomorro"))) {
            w->days = (int)today + 1;
        } else if (is(i, e, "today|tonight")) {
            w->days = (int)today;
            n = is(i, e, "today"); /* tonight also says the hour */
            if (!n)
                break;
        } else if ((k = month(i, e))) {
            if (day_number(i + 1 + (i + 1 < e && is(i + 1, e, "the")), e, &f))
                n = 2 + (is(i + 1, e, "the") != 0);
            else if (i > b && day_number(i - 1, e, &f))
                i--, n = 2;
            else if (i > b + 1 && is(i - 1, e, "of") && day_number(i - 2, e, &f))
                i -= 2, n = 3;
            if (n)
                w->days = (int)days_from(y, k, f);
        } else if (is(i, e, "the") && day_number(i + 1, e, &f) && i + 1 < e && isdigit((unsigned char)*low(i + 1)) && low(i + 1)[t.w[i + 1].len - 1] > '9') {
            w->days = (int)days_from(y, f < d ? m % 12 + 1 : m, f) + (f < d && m == 12 ? 365 : 0); /* the 5th */
            n = 2;
        } else if ((n = is(i, e, "next week|in one week|in a week"))) {
            w->days = (int)today + 7;
        } else if ((n = is(i, e, "new year's eve|new years eve|new year eve"))) {
            if (is(i + n, e, "party|dinner")) /* its name, when it is all there is */
                n = has(b, e, "december|31") >= 0 ? 0 : n;
            if (n)
                w->days = (int)days_from(y, 12, 31);
        } else if ((n = is(i, e, "new year's day|new years day|new year day"))) {
            w->days = (int)days_from(y, 1, 1);
        } else if ((n = is(i, e, "christmas eve"))) {
            w->days = (int)days_from(y, 12, 24);
        } else if ((n = is(i, e, "christmas day|christmas"))) {
            w->days = (int)days_from(y, 12, 25);
        } else if (is(i, e, "in") && (k = number(i + 1, e, &f)) && i + 1 + k < e && is(i + 1 + k, e, "days|day|weeks|week")) {
            w->days = (int)today + f * (*low(i + 1 + k) == 'w' ? 7 : 1);
            n = k + 2;
        } else {
            for (k = 0; k < 7 && !n; k++)
                if ((n = is(i, e, weekdays[k]))) {
                    int ahead = (k - (int)(today % 7) + 7) % 7;
                    w->days = (int)today + (ahead ? ahead : 7);
                }
        }
        if (n)
            break;
    }
    if (w->days < 0)
        return;
    if (w->days < today && w->days > today - 366)
        w->days = (int)days_from(y + 1, 1, 1) + w->days - (int)days_from(y, 1, 1); /* it was: next year's */
    w->tomorrow = w->days == today + 1;
    use(i, n);
    while (n && i > b && is(i - 1, e, "on|for|this|next|the|of|coming|by"))
        use(--i, 1);
}

static void find_time(int b, int e, struct when *w, int loose)
{
    int h = -1, m = 0, i, n = 0, late = 0, early = 0;
    w->h = -1;
    for (int strict = 1; strict >= 0 && h < 0; strict--) /* first what can only be a time, then "at 7", then any number */
        for (i = b; i < e && h < 0; i++) {
            int a = -1, c = -1, k, off = 0, end = 0;
            if (t.w[i].used)
                continue;
            if (is(i, e, "noon|midday")) {
                h = 12, n = 1;
            } else if (is(i, e, "midnight")) {
                h = 0, n = 1;
            } else if ((k = is(i, e, "half|a quarter|quarter")) || (k = number(i, e, &off))) {
                int j = i + k + (i + k < e && is(i + k, e, "minutes|minute|min")), to, v;
                if (!off)
                    off = is(i, e, "half") ? 30 : is(i, e, "a quarter|quarter") ? 15 : 0;
                if (off && off < 60 && j < e && is(j, e, "past|to|after|before") && ((to = number(j + 1, e, &v)) || (j + 1 < e && (v = atoi(low(j + 1))) && (to = 1))) && v < 25) {
                    int back = is(j, e, "to|before");
                    h = back ? (v == 1 ? 12 : v - 1) : v;
                    m = back ? 60 - off : off;
                    n = j + 1 + to - i;
                    if (strstr(low(i + n - 1), "pm"))
                        late = 1;
                    break;
                }
            }
            if (h >= 0)
                break;
            if ((sscanf(low(i), "%2d:%2d%n", &a, &c, &end) == 2 || sscanf(low(i), "%2d.%2d%n", &a, &c, &end) == 2 || sscanf(low(i), "%2dh%2d%n", &a, &c, &end) == 2) &&
                a >= 0 && a < 24 && c >= 0 && c < 60 && !isdigit((unsigned char)low(i)[end])) {
                h = a, m = c, n = 1;
                late = low(i)[end] == 'p', early = low(i)[end] == 'a';
            } else if (sscanf(low(i), "%2d%n", &a, &end) == 1 && a >= 0 && a < 25 && (!strncmp(low(i) + end, "am", 2) || !strncmp(low(i) + end, "pm", 2) || !strcmp(low(i) + end, "h"))) {
                h = a, n = 1;
                late = low(i)[end] == 'p', early = low(i)[end] == 'a';
            } else if ((k = number(i, e, &a)) && a >= 0 && a < 25) {
                int next = i + k, v = 0, more = next < e && !t.w[next].used ? number(next, e, &v) : 0;
                int said = next < e && is(next, e, "am|pm|a.m|p.m|o'clock|oclock|in the morning|in the evening|in the afternoon|at night|tonight|hours|sharp|this evening");
                int led = i > b && is(i - 1, e, "at|by|around|about|as|until|for|to");
                if (more && v > 9 && v < 60 && (led || !strict))
                    h = a, m = v, n = k + more;
                else if (said || (led && (i > b && is(i - 1, e, "at|around|by"))) || (!strict && (led || loose)))
                    h = a, n = k;
            }
            if (h >= 0)
                break;
        }
    if (h < 0) {
        if ((i = has(b, e, "tonight|this evening")) >= 0 && loose)
            w->h = 20, w->m = 0, use(i, is(i, e, "tonight|this evening"));
        return;
    }
    if (h == 24)
        h = 0;
    int from = i, end = i + n;
    for (int k; end < e && (k = is(end, e, "am|pm|a.m|p.m|o'clock|oclock|in the morning|in the evening|in the afternoon|at night|in the night|tonight|hours|sharp|this evening|of the morning|of the evening|of the afternoon|of the night|in morning|in evening|h")); end += k) {
        late |= is(end, e, "pm|p.m|in the evening|in the afternoon|at night|in the night|tonight|this evening|of the evening|of the afternoon|of the night|in evening") != 0;
        early |= is(end, e, "am|a.m|in the morning|of the morning|in morning") != 0;
    }
    if (has(b, e, "tonight|evening|afternoon") >= 0)
        late = 1;
    if (has(b, e, "morning") >= 0)
        early = 1;
    w->h = early ? (h == 12 ? 0 : h) : late && h < 12 && h > 0 ? h + 12 : h;
    w->m = m;
    w->tomorrow = early || late || h > 12; /* here: the half of the day is known */
    while (from > b && is(from - 1, e, "at|by|around|about|for|the"))
        from--;
    use(from, end - from);
    for (int k, j = b; j < e; j++) /* tonight, in the morning: said with the hour already */
        if (!t.w[j].used && (k = is(j, e, "tonight|in the morning|in the evening|in the afternoon|this evening|this afternoon")))
            use(j, k);
}

static void find_daily(int b, int e, struct when *w)
{
    for (int k, i = b; i < e; i++)
        if ((k = is(i, e, "every day|everyday|every morning|every evening|every night|each day|each morning|all the days|all days|all the mornings|daily"))) {
            w->daily = 1;
            use(i, k);
        }
}

/* ---- names ---- */

static int kind_of(const char *name, size_t n, char *real, int loose) /* 'f', 'd' or 0; real: as it is on the disk */
{
    const char *found = NULL;
    int many = 0;
    if (!n)
        return 0;
    for (int pass = 0; pass < (loose ? 3 : 1) && !found; pass++) /* the name; without its ending; with a slip */
        for (const char *p = t.about->names; p && *p; p += strlen(p) + 1) {
            const char *dot = strrchr(p + 2, '.');
            size_t full = strlen(p + 1), stem = dot ? (size_t)(dot - p - 1) : full;
            int same = pass == 0 ? full == n && !strncasecmp(p + 1, name, n) : pass == 1 ? stem == n && !strncasecmp(p + 1, name, n)
                       : n > 4 && (near(p + 1, full, name, n) || near(p + 1, stem, name, n));
            if (same)
                found = p, many += pass > 0;
        }
    if (!found || many > 1)
        return 0;
    snprintf(real, WORDS_KEEP, "%s", found + 1);
    return *found;
}

/* The first file or directory (want 'f', 'd' or 0) named in b..e: its words are used. "it" is the last one. */
static int find_name(int b, int e, int want, char *real, int *at)
{
    char one[WORDS_KEEP];
    for (int loose = 0; loose < 2; loose++)
        for (int i = b; i < e; i++) {
            if (t.w[i].used || (loose && is(i, e, "the|a|an|my|file|files|folder|folders|document|show|open|read|delete|remove|run|share|send|copy|move|in|to|into|from|what|this|that")))
                continue;
            for (int k = 3; k; k--) {
                if (i + k > e)
                    continue;
                size_t len = join(one, sizeof one, i, i + k, 0);
                int kind = kind_of(one, len, real, loose);
                if (!kind && k == 1 && len > 1 && one[len - 1] == '/')
                    kind = kind_of(one, len - 1, real, 0);
                if (!kind || (want && kind != want))
                    continue;
                use(i, k);
                if (at)
                    *at = i;
                return kind;
            }
        }
    return 0;
}

static int it(int b, int e, char *real, int *at) /* "it", "that file": the last one */
{
    int i = has(b, e, "the original|the old one");
    const char *from = t.about->source;
    if ((i < 0 || !*from) && *t.about->place && (i = has(b, e, "there|that folder|the folder|this folder|inside|in it|into it")) >= 0) {
        from = t.about->place;
    } else if (i < 0 || !*from) {
        i = has(b, e, "it|that file|this file|that folder|this folder|the last file|last file|the same file|that one|this one|the file|the folder|that|this|them|inside|its");
        from = t.about->file;
    }
    if (i < 0 || !*from)
        return 0;
    snprintf(real, WORDS_KEEP, "%s", from);
    use(i, is(i, e, "the original|the old one|that file|this file|that folder|this folder|the last file|last file|the same file|that one|this one|the file|the folder|it|that|this|them|inside|there|in it|into it|its"));
    if (at)
        *at = i;
    size_t n = strlen(real);
    for (const char *p = t.about->names; p && *p; p += strlen(p) + 1)
        if (!strncmp(p + 1, real, n + 1))
            return *p;
    return strchr(real, '.') ? 'f' : 'd';
}

/* A name that is not on the disk yet: a word with a dot, or what stands after "called", "file"... */
static int new_name(int b, int e, char *to, const char *lead)
{
    int i = has(b, e, "called|named|with name|with the name|name it|call it|titled");
    if (i >= 0) {
        i += is(i, e, "called|named|with name|with the name|name it|call it|titled");
    } else {
        for (int k = b; k < e && i < 0; k++)
            if (!t.w[k].used && strchr(low(k), '.') && low(k)[0] != '.')
                i = k, e = k + 1;
        if (i < 0 && (i = has(b, e, lead)) >= 0)
            i += is(i, e, lead);
    }
    if (i < 0)
        return 0;
    peel(&i, e, "the|a|an|my|new|file|folder|as|to|into|directory|name|be|for|of|with");
    peel_end(i, &e, polite_end);
    int stop = has(i, e, "for writing|to write|so|for me|in here|here|and");
    if (stop > i)
        e = stop;
    peel_end(i, &e, "file|folder|directory|instead");
    char name[WORDS_KEEP];
    size_t n = join(name, sizeof name, i, e, 0);
    for (size_t k = 0; k <= n; k++)
        to[k] = name[k] == ' ' ? '-' : name[k];
    return n > 0;
}

static void put_name(char *line, const char *name)
{
    size_t n = strlen(line);
    int quote = strchr(name, ' ') != NULL;
    snprintf(line + n, PLAN_LINE - n, quote ? " \"%s\"" : " %s", name);
}

/* ---- one order ---- */

static int text_of(int b, int e, char *line, const char *front)
{
    char text[PLAN_LINE];
    peel(&b, e, polite);
    peel(&b, e, front);
    peel_end(b, &e, polite_end);
    size_t n = strlen(line), len = join(text, sizeof text, b, e, 0);
    if (len)
        snprintf(line + n, PLAN_LINE - n, " %.*s", (int)(PLAN_LINE - n - 2), text);
    return len > 0;
}

static int site(int b, int e, char *line) /* an address, or a name that has one */
{
    static const char *const known[] = { "wikipedia", "google", "youtube", "github", "reddit", "bbc", "amazon", "twitter", "instagram", "facebook",
                                         "netflix", "spotify", "gmail", "cnn", "ebay", "linkedin", "stackoverflow", "cloudflare", "microsoft", "apple", "yahoo" };
    size_t n = strlen(line);
    for (int i = b; i < e; i++)
        if (!t.w[i].used && (strchr(low(i), '.') || strchr(low(i), ':')) && strlen(low(i)) > 3) {
            snprintf(line + n, PLAN_LINE - n, " %.*s", (int)(PLAN_LINE - n - 2), t.text + t.w[i].at);
            return 1;
        }
    for (int i = b; i + 2 < e; i++)
        if (is(i + 1, e, "dot")) {
            snprintf(line + n, PLAN_LINE - n, " %.60s.%.20s", low(i), low(i + 2));
            return 1;
        }
    for (int i = b; i < e; i++)
        for (size_t k = 0; k < COUNT(known); k++)
            if (!strcmp(low(i), known[k])) {
                snprintf(line + n, PLAN_LINE - n, " %s.%s", known[k], k ? "com" : "org");
                return 1;
            }
    return 0;
}

static int which(int b, int e) /* the third, number 3, the last: 1 is the newest */
{
    int d, v;
    for (int i = b; i < e; i++) {
        if (is(i, e, "last|latest|newest|recent|that|it|new") && !(i + 1 < e && number(i + 1, e, &v)))
            return 1;
        if (day_number(i, e, &d) || (number(i, e, &d) && d > 0))
            return d;
    }
    return 0;
}

static int calc_line(int b, int e, char *line)
{
    static const struct { const char *word, *op; } ops[] = {
        { "plus|and|added to|add", "+" }, { "minus|less|take away", "-" }, { "times|multiplied by|multiply by|x|by", "*" }, { "divided by|divide by|over|between", "/" },
        { "percent of|per cent of|% of", "/100*" }, { "to the power of|raised to", "^" }, { "squared", "^2" }, { "cubed", "^3" }, { "point", "." } };
    int divide = has(b, e, "divide|split") >= 0 && has(b, e, "divided") < 0, multiply = has(b, e, "multiply|product") >= 0, sub = has(b, e, "subtract|substract"), half = 0;
    size_t n = (size_t)snprintf(line, PLAN_LINE, "calc ");
    size_t start = n;
    int digits = 0, operators = 0, v, k, open = 0;
    char first[24] = "";
    for (int i = b; i < e && n + 24 < PLAN_LINE; ) {
        const char *s = low(i);
        if ((k = number(i, e, &v))) {
            n += (size_t)snprintf(line + n, PLAN_LINE - n, "%d%s", v, open ? ")" : "");
            open = 0;
            digits++;
            i += k;
            continue;
        }
        if ((k = is(i, e, "square root of|the square root of|root of"))) {
            n += (size_t)snprintf(line + n, PLAN_LINE - n, "sqrt(");
            open = operators = 1;
            digits++;
            i += k;
            continue;
        }
        if ((k = is(i, e, "half of|the half of")))
            half = 1, i += k - 1;
        size_t j = 0;
        for (k = 0; j < COUNT(ops) && !(k = is(i, e, ops[j].word)); j++)
            ;
        if (k && digits) {
            const char *op = (j == 0 || j == 2) && is(i, e, "and|by") ? (divide ? "/" : multiply ? "*" : is(i, e, "by") ? "*" : "+") : ops[j].op;
            if (n > start && strchr("+-*/.^", line[n - 1]) && op[0] != '-')
                n--;
            n += (size_t)snprintf(line + n, PLAN_LINE - n, "%s", op);
            operators++;
            i += k;
            continue;
        }
        if (sub >= 0 && i > sub && is(i, e, "from") && digits) { /* subtract 5 from 20 */
            snprintf(first, sizeof first, "%.*s", (int)(n - start < 20 ? n - start : 20), line + start);
            n = start;
            i++;
            operators++;
            continue;
        }
        if (strpbrk(s, "0123456789") && strspn(s, "0123456789.,+-*/()^%x\xC3\x97") == strlen(s)) { /* 12*9, 3.5, 1,000, 20% */
            for (; *s; s++)
                if (*s == '%')
                    n += (size_t)snprintf(line + n, PLAN_LINE - n, "/100"), operators++;
                else if (*s != ',' && *s != '\x97')
                    line[n++] = *s == 'x' || *s == '\xC3' ? '*' : *s, operators += strchr("+-*/^x\xC3", *s) != NULL;
            digits++;
            if (i + 1 < e && s[-1] == '%' && is(i + 1, e, "of"))
                line[n++] = '*', i++;
        } else if (strspn(s, "+-*/()^%x\xC3\x97") == strlen(s) && digits) {
            for (; *s; s++)
                if (*s != '\x97')
                    line[n++] = *s == 'x' || *s == '\xC3' ? '*' : *s, operators++;
        }
        i++;
    }
    line[n] = '\0';
    while (n > start && strchr("+-*/.^", line[n - 1]))
        line[--n] = '\0';
    if (*first)
        snprintf(line + n, PLAN_LINE - n, "-%s", first);
    if (half && digits) {
        snprintf(line + n, PLAN_LINE - n, "/2");
        operators++;
    }
    return digits && operators && n > start;
}

static const char front_time[] = "set|put me|put|make|create|add|start|give me|i want|remind me|remember me|remind|wake me up|wake me|wake|tell me|ping me|notify me|warn me|"
                                 "alert me|call me|let me know|ring|begin|timer|alarm|alarms|countdown|count down|count|reminder|clock|an|a|the|my|me|one|new|another|to|for|that|at|"
                                 "about|called|named|saying|with|it|on|up|and|also|when|down|is time to|it is time to|it's time to|of|want|i need|need|do";

static int time_text(int b, int e, char *line)
{
    static const char marks[] = "remind me to|remind me of|remind me that|remind me about|reminder to|reminder for|remember me to|remember me|remind me|remember to|tell me to|called|named|saying|with text|with the text";
    char text[PLAN_LINE];
    int i = has(b, e, marks);
    if (i >= 0 && !t.w[i].used) {
        int k = i + is(i, e, marks), rest = k;
        peel(&rest, e, front_time);
        if (rest < e)
            b = k;
        else
            use(i, k - i);
    }
    peel(&b, e, polite);
    peel(&b, e, front_time);
    peel(&b, e, polite);
    peel_end(b, &e, "please|pls|thanks|to|for|at|on|in|it|alarm|timer|reminder|and|an|a|the|set|me|wake up|wake me up|wake me|remind me|up|be|i gotta|gotta|get up|put|start|now|then|also|ok|from now|with|clock|countdown|for me|by|go|i want|set something|something|be up|get up|be|i must|must|have to|i have to|give me a heads up|heads up|a heads up|give me|heads|ring me|buzz me|alert me|warn me|notify me|tomorrow|please|on the dot|dot|exactly|so i");
    size_t n = strlen(line), len = join(text, sizeof text, b, e, 0);
    if (!len && has(0, t.n, "for it|about it|of it") >= b && *t.about->text)
        len = (size_t)snprintf(text, sizeof text, "%s", t.about->text);
    if (len)
        snprintf(line + n, PLAN_LINE - n, " %.*s", (int)(PLAN_LINE - n - 2), text);
    return len > 0;
}

static void event(int b, int e, struct when *w, char *line)
{
    int y, m, d, k;
    char text[PLAN_LINE];
    long days = w->days >= 0 ? w->days : (long)(t.about->now / DAY);
    if (w->h >= 1 && w->h < 7 && !w->tomorrow)
        w->h += 12; /* the dentist at 5 */
    date_of(days, &y, &m, &d);
    snprintf(line, PLAN_LINE, "cal add %04d-%02d-%02d %d:%02d", y, m, d, w->h < 0 ? 9 : w->h, w->h < 0 ? 0 : w->m);
    for (int i = b; i < e; i++)
        if ((k = is(i, e, "add to calendar|add to the calendar|to the calendar|in the calendar|on the calendar|to my calendar|in my calendar|on my calendar|in calendar|to calendar|on calendar|to the agenda|in the agenda|in my agenda|to my agenda|into my calendar|into the calendar|the calendar"))) {
            int from = i;
            if (i > b && is(i - 1, e, "it|that|this") && i - 2 >= b && is(i - 2, e, "put|add|save|write|note|mark|pin|stick"))
                from = i - 2;
            use(from, i + k - from);
        }
    peel(&b, e, polite);
    peel(&b, e, "add|put|write|schedule|plan|create|make|save|set|book|i have got|i have|i've got|i got|there is|there's|we have|remind me of|remind me|mark|an|a|the|my|new event|new appointment|event|calendar|called|named|for|about|to|that|on|at|in|it|note|saying|of|is|it is|reminder|entry");
    peel_end(b, &e, "please|pls|to|for|at|on|in|it|and|the|a|put|add|thanks|calendar|event|is|i have|from|then|save|too|also|save the date");
    size_t n = strlen(line);
    if (!join(text, sizeof text, b, e, 0) && *t.about->text)
        snprintf(text, sizeof text, "%s", t.about->text);
    snprintf(line + n, PLAN_LINE - n, " %.*s", (int)(PLAN_LINE - n - 2), *text ? text : "event");
}

static const struct { const char *action, *line; int ask; } plain[] = {
    { "where_folder", "pwd", 0 }, { "clear_screen", "clear", 0 }, { "memory", "mem", 0 }, { "list_apps", "apps", 0 }, { "wifi_state", "wifi", 0 },
    { "wifi_off", "wifi off", 1 }, { "keyboard_connect", "bt", 0 }, { "keyboard_pair", "bt pair", 0 }, { "keyboard_forget", "bt off", 1 },
    { "sound_connect", "bt sound", 0 }, { "sound_forget", "bt sound off", 1 }, { "date", "date", 0 }, { "list_alarms", "alarm", 0 }, { "calendar", "cal", 0 },
    { "stopwatch", "stopwatch", 0 }, { "update", "update", 0 }, { "read_mail", "mail", 0 }, { "open_notes", "note", 0 } };

static int same(const char *a, const char *b) { return !strcmp(a, b); }

/* The line for one action, from the words b..e. 0: these words do not fit it. */
static int line_for(const char *act, int b, int e, struct plan *plan)
{
    char *line = plan->step[plan->n].line, a[WORDS_KEEP] = "", c[WORDS_KEEP] = "";
    const char **missing = &plan->step[plan->n].missing;
    int *ask = &plan->step[plan->n].ask, i, at = b, v = 0;
    struct when w = { -1, 0, 0, -1, 0 };
    long secs;
    *missing = NULL;
    *ask = 0;
    for (i = b; i < e; i++)
        t.w[i].used = 0;
    line[0] = '\0';
    for (size_t k = 0; k < COUNT(plain); k++)
        if (same(act, plain[k].action)) {
            snprintf(line, PLAN_LINE, "%s", plain[k].line);
            *ask = plain[k].ask;
            return 1;
        }
    /* files */
    if (same(act, "list_files")) {
        static const char ends[] = "txt|csv|bas|md|py|jpg|jpeg|png|json|html|log|.txt|.csv|.bas|.md|.py|.jpg|.jpeg|.png|.json|.html|.log";
        strcpy(line, "ls");
        if (find_name(b, e, 'd', a, NULL))
            put_name(line, a);
        if ((i = has(b, e, ends)) >= 0)
            snprintf(line + strlen(line), PLAN_LINE - strlen(line), " | grep .%s", low(i) + (*low(i) == '.'));
        return 1;
    }
    if (same(act, "go_folder")) {
        strcpy(line, "cd");
        if (find_name(b, e, 'd', a, NULL) || (has(b, e, "it|there|inside|that folder") >= 0 && it(b, e, a, NULL) == 'd') || new_name(b, e, a, "folder|directory|into"))
            put_name(line, a);
        else if (has(b, e, "home|root") >= 0)
            strcpy(line, "cd");
        else if (has(b, e, "back|up|parent|previous|out|above|before|outside|leave|exit") >= 0)
            strcpy(line, "cd ..");
        else if (has(b, e, "home|root|main|start|beginning|top|first") < 0 && new_name(b, e, a, "to|enter|inside|in|cd"))
            put_name(line, a);
        return 1;
    }
    if (same(act, "read_file") || same(act, "edit_file") || same(act, "run_program") || same(act, "share")) {
        int reads = act[0] == 'r' && act[1] == 'e', shares = act[0] == 's', edits = act[0] == 'e';
        strcpy(line, reads ? "cat" : edits ? "edit" : shares ? "share" : "run");
        int kind = shares && has(b, e, "from my phone|from the phone|from phone") >= 0 ? 0 : find_name(b, e, reads || shares ? 0 : 'f', a, NULL);
        if (!kind)
            for (i = b; i < e && !kind; i++)
                if (strchr(low(i), '.') && low(i)[0] != '.' && !shares) {
                    snprintf(a, sizeof a, "%.*s", WORDS_KEEP - 1, t.text + t.w[i].at);
                    kind = 'f';
                }
        if (!kind && !(shares && has(b, e, "files|things|stuff|photos|pictures|from my phone|from the phone|from phone") >= 0) && !(edits && has(b, e, "new|called|named") >= 0))
            kind = it(b, e, a, NULL);
        if (!kind && !shares && new_name(b, e, a, edits ? "file|write|edit|document" : reads ? "file|read" : "program|run|script"))
            kind = 'f';
        if (kind == 'd' && reads)
            strcpy(line, "ls");
        if (kind)
            put_name(line, a);
        else if (!shares)
            *missing = "which file?";
        return 1;
    }
    if (same(act, "copy_file") || same(act, "rename_file")) {
        int moves = act[0] == 'r', from = b;
        if (!moves && plan->n && *t.about->file && !strncmp(plan->step[plan->n - 1].line, "cp ", 3) && !find_name(b, e, 'f', a, NULL) && has(b, e, "it|that|this|to|into") < 0 && find_name(b, e, 'd', c, NULL)) {
            strcpy(line, "cp"); /* "copy a.txt into work and trips" */
            put_name(line, *t.about->source ? t.about->source : t.about->file);
            snprintf(c + strlen(c), sizeof c - strlen(c), "/");
            put_name(line, c);
            return 1;
        }
        for (i = b; i < e; i++)
            t.w[i].used = 0;
        if (moves && (i = is(b, e, "call it|name it|rename it|rename it to|call it instead")) && *t.about->file && b + i < e) {
            strcpy(line, "mv");
            *ask = 1;
            put_name(line, t.about->file);
            b += i;
            peel_end(b, &e, polite_end);
            size_t n = join(c, sizeof c, b, e, 0);
            for (size_t k = 0; k < n; k++)
                if (c[k] == ' ')
                    c[k] = '-';
            put_name(line, c);
            return 1;
        }
        strcpy(line, moves ? "mv" : "cp");
        *ask = moves;
        int that = has(b, e, "it|that file|this file|that|this"), stop = has(b, e, "to|into|in|inside|as|called|named");
        int named = find_name(b, stop > b ? stop : e, 0, a, &at) || find_name(b, e, 0, a, &at);
        if (named && that >= 0 && that < at) { /* "copy it into trips" */
            for (i = b; i < e; i++)
                t.w[i].used = 0;
            named = it(b, e, a, &at);
        }
        if (!named && !it(b, e, a, &at) && !new_name(b, e, a, "file|copy|rename|move")) {
            *missing = "which file, and the new name?";
            return 1;
        }
        put_name(line, a);
        for (i = at; i < e; i++)
            if (is(i, e, "to|into|in|inside|as|called|named|with name|on|by|for|with the name|under|there|name it|call it|name the copy|call the copy|name the new one|call the new one") && !t.w[i].used)
                break;
        from = i < e ? i : b;
        int kind = find_name(from, e, 'd', c, NULL);
        if (!kind && i < e && has(from, e, "that folder|there|inside|in it|into it|it") >= 0 && has(from, e, "name it|call it") < 0)
            kind = it(from, e, c, NULL) == 'd' ? 'd' : 0;
        if (kind) {
            snprintf(c + strlen(c), sizeof c - strlen(c), "/");
            put_name(line, c);
            return 1;
        }
        if (i < e) {
            int s = i + is(i, e, "to|into|in|inside|as|called|named|with name|on|by|for|with the name|under|there|name it|call it|name the copy|call the copy|name the new one|call the new one");
            if (has(s, e, "called|named|with name") >= 0)
                s = has(s, e, "called|named|with name") + 1;
            peel(&s, e, "the|a|an|my|new|file|folder|be|name|it|called|named");
            int last = e;
            peel_end(s, &last, polite_end);
            peel_end(s, &last, "folder|file|directory|instead");
            int cut = has(s, last, "in case|just in case|so|because");
            if (cut > s)
                last = cut;
            char name[WORDS_KEEP];
            size_t n = join(name, sizeof name, s, last, 0);
            for (size_t k = 0; k < n; k++)
                if (name[k] == ' ')
                    name[k] = '-';
            if (n) {
                if (has(i, e, "folder|directory") >= 0 && !strchr(name, '.'))
                    snprintf(name + n, sizeof name - n, "/");
                put_name(line, name);
                return 1;
            }
        }
        if (moves) {
            *missing = "the new name?";
        } else { /* a copy, no name said: report.txt -> report-copy.txt */
            const char *dot = strrchr(a, '.');
            size_t stem = dot && dot > a ? (size_t)(dot - a) : strlen(a);
            snprintf(c, sizeof c, "%.*s-copy%s", (int)(stem < 60 ? stem : 60), a, dot && dot > a && strlen(dot) < 12 ? dot : "");
            put_name(line, c);
        }
        return 1;
    }
    if (same(act, "delete_file")) {
        strcpy(line, "rm");
        *ask = 1;
        for (v = 0; v < 6 && find_name(b, e, 0, a, NULL); v++)
            put_name(line, a);
        if (!v && ((has(b, e, "called|named") < 0 && it(b, e, a, NULL)) || new_name(b, e, a, "file|folder|directory|delete|remove|erase|rm|trash")))
            v = 1, put_name(line, a);
        if (!v)
            *missing = "which file?";
        return 1;
    }
    if (same(act, "make_folder")) {
        strcpy(line, "mkdir");
        int last = e;
        if ((i = has(b, e, "called|named|with name|with the name|name it|call it")) >= 0) {
            b = i + is(i, e, "called|named|with name|with the name|name it|call it");
        } else {
            if ((i = has(b, e, "for|folder|directory")) >= 0 && i + 1 < e)
                b = i;
            peel(&b, e, polite);
            peel(&b, e, "make me|make|create|add|new|a|an|the|folder|directory|mkdir|for|my|me|one|to put|keep|here|to|start|another|where|i can");
        }
        peel(&b, e, "the|a|an|my");
        peel_end(b, &last, polite_end);
        peel_end(b, &last, "folder|directory|here|in here|there|in there|in it|inside|inside it");
        if ((i = has(b, last, "in|inside|into")) > b && find_name(i, last, 'd', a, NULL)) { /* "a folder summer inside photos" */
            snprintf(c, sizeof c, "%.*s/", WORDS_KEEP - 2, a);
            last = i;
        }
        size_t in = strlen(c), n = join(c + in, sizeof c - in, b, last, 0);
        for (size_t k = in; k < in + n; k++)
            if (c[k] == ' ' || c[k] == '/')
                c[k] = '-';
        if (n)
            put_name(line, c);
        else
            *missing = "what name?";
        return 1;
    }
    if (same(act, "find_text")) {
        static const char drop[] = "find|search|look|looking|mention|mentions|mentioned|write|wrote|written|save|saved|put|jot|jotted|note|noted|notes|file|files|document|documents|text|folder|"
                                   "stuff|word|words|say|says|which|anything|something|everything|own|did|i|me|in|my|the|through|inside|for|where|about|please|can|you|have|has|had|of|all|what|is|there|"
                                   "contains|contain|containing|with|a|an|to|check|if|from|on|that|show|do|any|was|were|it|down|up|and|then|lines|line|every|ever|tell|need|want|locate|talk|talks|talking|are|computer|here";
        peel_end(b, &e, "things|everything|anywhere|everywhere|somewhere|disk|my disk|this computer|computer");
        for (i = b; i < e; i++)
            if (is(i, e, drop))
                t.w[i].used = 1;
        for (i = b; i + 1 < e; i++) /* "find milk in todo.txt" */
            if (is(i, e, "in|inside|from|of") && find_name(i + 1, e, 'f', a, NULL)) {
                char *dot = strchr(a, '.');
                if (dot && has(i + 1, e, "file") < 0 && !strchr(low(i + 1), '.'))
                    break;
                if (!dot && has(i + 1, e, "file") < 0)
                    break;
                size_t n = join(c, sizeof c, b, i, 0);
                if (!n)
                    break;
                snprintf(line, PLAN_LINE, strchr(c, ' ') ? "grep \"%s\"" : "grep %s", c);
                put_name(line, a);
                return 1;
            }
        int f = -1;
        for (i = b; i < e; i++)
            if (strchr(low(i), '.'))
                t.w[i].used = 0;
        if (find_name(b, e, 'f', a, &f) && (strchr(low(f), '.') || has(b, e, "file") >= 0)) { /* "which lines of budget.csv mention rent" */
            if (join(c, sizeof c, b, e, 0)) {
                snprintf(line, PLAN_LINE, strchr(c, ' ') ? "grep \"%s\"" : "grep %s", c);
                put_name(line, a);
                return 1;
            }
            t.w[f].used = 0;
        }
        strcpy(line, "find");
        if (!text_of(b, e, line, ""))
            *missing = "find what?";
        return 1;
    }
    if (same(act, "add_note")) {
        int last = e;
        strcpy(line, "note");
        peel(&b, e, polite);
        static const char *const leads[] = { /* one of each group at most, so that the note's own words stay */
            "write in my notes|add to my notes|put in my notes|save in my notes|write in the notes|add in my notes|in my notes|take a note|take note|make a note|make note|write a note|write me a note|leave a note|add a note|save a note|create a note|new note|"
            "leave me a note|make me a note|put a note|quick note|note to self|note down|write down|jot down|write|note|jot|save|add|put|remind me|don't let me forget|dont let me forget|do not let me forget|"
            "remember me|remember|don't forget|dont forget|do not forget|keep in mind|memo|reminder|save this|write this|note this|keep a note|keep|annotate|register|log",
            "this down|down this|this|down|for me|for later|here|quickly", "in my notes|to my notes|in the notes|to the notes", "that says|which says|saying|says|that|to|about|of|for", "that says|that i have to|that i need to" };
        for (size_t k = 0; k < COUNT(leads); k++)
            if (b < e)
                b += is(b, e, leads[k]);
        peel_end(b, &last, polite_end);
        peel_end(b, &last, "to my notes|in my notes|in a note|as a note|on my list|to the notes|in the notes|in notes|to notes|into my notes|in my note|down|on a note");
        if (e - b == 2 && is(b, e, "in it|in there|inside it"))
            b = e;
        if (!join(line + 4 + 1, PLAN_LINE - 5, b, last, 0))
            *missing = "note what?";
        else
            line[4] = ' ';
        return 1;
    }
    /* the network and the web */
    if (same(act, "wifi_join")) {
        strcpy(line, "wifi");
        if ((i = has(b, e, "called|named|network|to|join|wifi")) < 0)
            return 1;
        peel(&i, e, "called|named|network|to|join|wifi|the|my|a|an|internet|wi-fi|wireless|in|at|of|with|name|is|on|please|any|some|connect|one|now|for me|router|home|house|again|me|connection|online|web|work|and|net|different|another|new|other");
        peel_end(i, &e, polite_end);
        peel_end(i, &e, "network|wifi|wi-fi|internet|router|please|again");
        if (join(a, sizeof a, i, e, 0))
            put_name(line, a);
        return 1;
    }
    if (same(act, "ping")) {
        strcpy(line, "ping");
        if (site(b, e, line))
            return 1;
        if ((i = has(b, e, "ping|reach|reaching|contact|if|is|test")) >= 0) {
            static const char skip[] = "ping|reach|reaching|contact|if|is|test|the|a|an|my|server|host|that|to|machine|computer|site|website|it|there|this|can|i|you|connection|with|works|up|network|some|one|for me|please|answers|called|named|address";
            peel(&i, e, skip);
            if (i < e && !is(i, e, "alive|answering|responding|online|down|working|address|and|does|see|on"))
                snprintf(line + 4, PLAN_LINE - 4, " %s", low(i));
            else if (has(b, e, "router") >= 0)
                strcpy(line, "ping router");
        }
        if (!line[4])
            *missing = "which address?";
        return 1;
    }
    if (same(act, "ssh")) {
        strcpy(line, "ssh");
        for (i = b; i < e; i++)
            if (strchr(low(i), '@')) {
                snprintf(line + 3, PLAN_LINE - 3, " %.100s", t.text + t.w[i].at);
                return 1;
            }
        int user = has(b, e, "as|user|username"), host = -1;
        for (i = b; i < e; i++)
            if (strchr(low(i), '.'))
                host = i;
        if (host < 0 && user >= 0 && (host = has(b, user, "to|into|in|on")) >= 0)
            peel(&host, user, "to|into|in|on|the|my|computer|server|machine");
        if (user >= 0)
            peel(&user, e, "as|user|username|the|is|named|called");
        if (user >= 0 && user < e && host >= 0 && host < e && host != user)
            snprintf(line + 3, PLAN_LINE - 3, " %.40s@%.80s", low(user), low(host));
        else
            *missing = "who and where? (name@host)";
        return 1;
    }
    if (same(act, "telegram")) {
        strcpy(line, "tg");
        if ((i = has(b, e, "wrote|said|sent")) > b && has(b, i, "what|if|did") >= 0 && has(b, i, "i|we|they|he|she|people|friends|everybody|anybody|anyone|someone|somebody") < 0) {
            int from = has(b, i, "what|if|did") + 1; /* "see what Ana wrote me on telegram" */
            peel(&from, i, "did|has|have");
            if (i - from < 4 && join(a, sizeof a, from, i, 1))
                snprintf(line + 2, PLAN_LINE - 2, " %s", a);
            return 1;
        }
        if ((i = has(b, e, "with|from|to|of|chat|tell|message|messages")) < 0)
            return 1;
        for (int k = i; k < e; k++)
            if (is(k, e, "with|from|to|of|tell"))
                i = k;
        peel(&i, e, "with|from|to|of|chat|chats|tell|message|messages|the|my|a|an|telegram|on|in|telegrams|new|unread|read|open|show|me|see|check|conversation|any|have|i|do|did|got|is|there|friends|app|who|wrote");
        peel_end(i, &e, polite_end);
        peel_end(i, &e, "telegram|on|in|chat|message|messages|my|the|conversation|wrote|said|new");
        int stop = has(i, e, "on telegram|in telegram|that|on|in");
        if (stop >= i)
            e = stop;
        if (e - i < 4 && join(a, sizeof a, i, e, 1))
            snprintf(line + 2, PLAN_LINE - 2, " %s", a);
        return 1;
    }
    if (same(act, "open_site") || same(act, "download")) {
        strcpy(line, act[0] == 'o' ? "web" : "get");
        if (!site(b, e, line)) {
            if (act[0] == 'o') {
                static const char open[] = "open|go to|visit|show me|show|load|browse|take me to|the|a|an|page|website|web|site|of|web page|webpage|internet|browser|to|enter|in|see|look at|homepage|home|me|start|launch|called|go|bring up|address";
                if (text_of(b, e, line, open)) {
                    memmove(line + 6, line + 3, strlen(line + 3) + 1);
                    memcpy(line, "search", 6);
                }
            } else {
                *missing = "which address?";
            }
        }
        return 1;
    }
    if (same(act, "web_search")) {
        strcpy(line, "search");
        peel_end(b, &e, polite_end);
        peel_end(b, &e, "on the internet|on the web|on google|in google|in the internet|on internet|in internet|online|with google|on the net|in the web|using google|do you know|tell me|i want to know");
        if (!text_of(b, e, line, "search|google|look up|look for|look|find out|find|check|the web|the internet|the net|web|internet|online|on google|on the internet|on the web|on internet|on web|in the web|in web|"
                                 "in google|in internet|in the internet|for|about|information about|info about|some information about|information on|info on|me|tell me|do you know|know|something about|results for|browse|"
                                 "i wonder|a web search for|do a search for|do a search about|search about|please|see|give me|show me|and see|query|web search|up"))
            *missing = "search what?";
        return 1;
    }
    if (same(act, "video") || same(act, "music") || same(act, "pictures")) {
        if (act[0] == 'p' && (i = has(b, e, "of the|the")) >= 0)
            t.w[i + is(i, e, "of the|the") - 1].used = 1;
        peel(&b, e, polite);
        peel_end(b, &e, plan->n ? "please|pls|plz|thanks|thank you|for me|if you can|will you|if possible|too|also" : "please|pls|plz|thanks|thank you|for me|if you can|will you|if possible");
        peel_end(b, &e, "play it|put it on|play that|put that on|play them|show me|show me images|show me pictures|show me some pictures|show me photos|show me pics|show me some photos|show me some images|show me videos|show me some videos|show me a video|show photos|show pictures|show images|i want to see them|i want to see it|i want to see|let me see them|i wanna see them");
        if ((i = has(b, e, "while i|while we|while cooking|while working|so i can|so that i|because i|until i")) > b + 1)
            e = i; /* why or when is not part of the search */
        if (has(b, e, "how do|how does|what do|what does") == b && is(e - 1, e, "look")) /* "how do red pandas look" */
            b += 2, e--;
        int whole = e;
        peel_end(b, &whole, "the whole album|the full album|whole album|full album|the entire album");
        if (whole < e && act[0] == 'm') {
            e = whole;
            peel(&b, e, "play|put on|listen to|the|record|album|me");
            strcpy(line, "music album");
            return text_of(b, e, line, "");
        }
        if ((i = has(b, e, "something|anything")) >= 0 && i < b + 3 && i + 1 < e && !is(i + 1, e, "by|from|about|on|of|with|in|for|like")) {
            b = i + 1; /* "something relaxing with piano" */
            if ((i = has(b, e, "with")) > b)
                t.w[i].used = 1;
            v = 0;
        }
        if (is(b, e, "put|throw|get") && e - b > 2 && is(e - 1, e, "on"))
            e--;
        if ((i = has(b, e, "play|put on|listen to|watch|throw on|blast")) > b && has(b, i, "video|videos|song|songs|search|find|music") < 0 && !is(i, e, "play it|put it on|play that|put that on|play them"))
            b = i; /* "i am bored, play something" */
        if (is(b, e, "play video|play videos") && !(b + 2 < e && is(b + 2, e, "of|about|on|for|from"))) /* a song's title */
            act = "music", v = 1;
        peel(&b, e, "i feel like watching|i feel like listening to|feel like watching|feel like listening to|i feel like|watching|listening to|i am in the mood for|in the mood for|i'm in the mood for|i love to|do you have|is there|are there|i would love|want|like to|feel like|use|go");
        size_t n = 0;
        for (t.part[0] = '\0', i = b; i < e; i++) {
            static const char known[] = "play|search|find|show|video|videos|song|songs|music|album|albums|artist|playlist|playlists|pictures|picture|photo|photos|images|image|pics|pic|youtube|pinterest|spotify|for|the|about|with|some|watch|listen|from|please|called|clips|singer|band|look|give|clip|track|put|on|me|of|by";
            if (t.w[i].used)
                continue;
            const char *word = is(i, e, known) == 1 ? low(i) : t.text + t.w[i].at;
            n += (size_t)snprintf(t.part + n, n < sizeof t.part ? sizeof t.part - n : 0, "%s%s", n ? " " : "", word);
        }
        return media_line(t.part, v ? NONE : act[0] == 'v' ? VIDEO : act[0] == 'm' ? SONG : PICTURE, line, PLAN_LINE);
    }
    if (same(act, "play_again")) {
        if (*t.about->media)
            snprintf(line, PLAN_LINE, "%s", t.about->media);
        return *line;
    }
    if (same(act, "repeat")) {
        if (*t.about->line || *t.about->media)
            snprintf(line, PLAN_LINE, "%s", *t.about->line ? t.about->line : t.about->media);
        return *line;
    }
    /* time */
    if (same(act, "timer") || same(act, "alarm") || same(act, "add_event")) {
        find_daily(b, e, &w);
        int spans = act[0] == 't' || (act[1] == 'l' && has(b, e, "in|for") >= 0) ? find_span(b, e, &secs) : 0;
        if (!spans) {
            find_date(b, e, &w);
            long day = w.days;
            find_time(b, e, &w, act[1] != 'd' && !(act[0] == 't'));
            if (act[1] == 'd' || (day > (long)(t.about->now / DAY) + 1 && !w.daily)) {
                event(b, e, &w, line);
                return 1;
            }
            if (w.h >= 0) {
                snprintf(line, PLAN_LINE, "alarm %d:%02d%s", w.h, w.m, w.daily ? " daily" : "");
                time_text(b, e, line);
                return 1;
            }
            strcpy(line, act[0] == 't' ? "timer" : "alarm");
            *missing = act[0] == 't' ? "how long? (10m)" : "what time? (7:30)";
            return 1;
        }
        strcpy(line, "timer ");
        size_t n = 6;
        if (secs >= 3600)
            n += (size_t)snprintf(line + n, PLAN_LINE - n, "%ldh", secs / 3600);
        if (secs / 60 % 60)
            n += (size_t)snprintf(line + n, PLAN_LINE - n, "%ldm", secs / 60 % 60);
        if (secs % 60)
            snprintf(line + n, PLAN_LINE - n, "%lds", secs % 60);
        time_text(b, e, line);
        return 1;
    }
    if (same(act, "stop_timer") || same(act, "stop_alarm")) {
        int number_ = 0;
        for (i = b; i < e && !number_; i++)
            if (number(i, e, &v) && v > 0 && !is(i, e, "one"))
                number_ = v;
        if (!number_)
            number_ = act[5] == 't' ? t.about->timer : t.about->alarm;
        if (number_)
            snprintf(line, PLAN_LINE, "alarm rm %d", number_);
        else
            strcpy(line, "alarm"); /* none or several: the list says their numbers */
        return 1;
    }
    if (same(act, "set_timezone")) {
        int sign = 1;
        for (i = b; i < e; i++) {
            const char *s = low(i);
            size_t skip = strcspn(s, "+-0123456789");
            if (is(i, e, "minus"))
                sign = -1;
            if ((s[skip] == '-' || s[skip] == '+' || isdigit((unsigned char)s[skip])) && strlen(s + skip) < 4) {
                v = atoi(s + skip);
                snprintf(line, PLAN_LINE, "tz %+d", s[skip] == '-' ? v : v * sign);
                return 1;
            }
            if (number(i, e, &v) && !is(i, e, "one hour")) {
                snprintf(line, PLAN_LINE, "tz %+d", v * sign);
                return 1;
            }
        }
        strcpy(line, "tz");
        *missing = "hours from UTC? (+1)";
        return 1;
    }
    if (same(act, "brighter") || same(act, "darker") || same(act, "set_brightness")) {
        int now = t.about->brightness ? t.about->brightness : 100, to = -1;
        for (i = b; i < e && to < 0; i++) {
            if (number(i, e, &v) && !is(i, e, "one"))
                to = act[0] != 's' && i > b && is(i - 1, e, "by") ? (act[0] == 'b' ? now + v : now - v) : v;
            else if (strchr(low(i), '%') && atoi(low(i)))
                to = atoi(low(i));
        }
        if (to < 0) {
            if (has(b, e, "maximum|max|full|highest|brightest|all the way up|top|most") >= 0)
                to = 100;
            else if (has(b, e, "minimum|min|lowest|darkest|least|all the way down") >= 0)
                to = 5;
            else if (has(b, e, "half|middle|medium") >= 0 && has(b, e, "bit") < 0)
                to = 50;
            else if (act[0] == 's') {
                strcpy(line, "brightness");
                *missing = "how bright? (5 to 100)";
                return 1;
            } else
                to = act[0] == 'b' ? now + 25 : now - 25;
        }
        to = to < 5 ? 5 : to > 100 ? 100 : to;
        snprintf(line, PLAN_LINE, "brightness %d", to);
        return 1;
    }
    if (same(act, "calc")) {
        if (calc_line(b, e, line))
            return 1;
        strcpy(line, "calc");
        *missing = "what sum? (2+2)";
        return 1;
    }
    /* mail and help */
    if (same(act, "open_mail") || same(act, "reply_mail")) {
        v = which(b, e);
        snprintf(line, PLAN_LINE, act[0] == 'o' ? "mail %d" : "mail reply %d", v ? v : 1);
        return 1;
    }
    if (same(act, "write_mail")) {
        strcpy(line, "mail new");
        for (i = b; i < e; i++)
            if (strchr(low(i), '@')) {
                put_name(line, low(i));
                break;
            }
        return 1;
    }
    if (same(act, "help")) {
        static const struct { const char *words, *cmd; } about[] = {
            { "calendar", "cal" }, { "alarm|alarms", "alarm" }, { "timer|timers", "timer" }, { "songs|song|music", "music" }, { "mail|email|mails|emails", "mail" }, { "wifi|internet", "wifi" },
            { "bluetooth|keyboard|headphones", "bt" }, { "notes|note", "note" }, { "copy", "cp" }, { "rename|move", "mv" }, { "delete|remove", "rm" }, { "folder|folders", "mkdir" },
            { "brightness", "brightness" }, { "telegram", "tg" }, { "calculator", "calc" }, { "video|videos|youtube", "yt" }, { "pictures|photos", "pins" }, { "edit|editor", "edit" },
            { "grep|head|wc|more|ls|cd|pwd|cat|cp|mv|rm|mkdir|mem|bt|ping|play|yt|pins|music|apps|ssh|tg|do|date|tz|cal|stopwatch|calc|web|search|get|share|update|find|run|clear|echo|ask", NULL } };
        strcpy(line, "help");
        for (i = b; i < e; i++)
            for (size_t k = 0; k < COUNT(about); k++)
                if (is(i, i + 1, about[k].words) && !is(i, e, "do|run|find|get|play|search|share|update|clear|ask|move|copy|edit|delete|remove|rename|note") ) {
                    snprintf(line, PLAN_LINE, "help %s", about[k].cmd ? about[k].cmd : low(i));
                    return 1;
                }
        if (has(b, e, "command|does|works|work") >= 0 || has(b, e, "how do i|how to|how can i") >= 0)
            for (i = b; i < e; i++)
                for (size_t k = 0; k < COUNT(about); k++)
                    if (is(i, i + 1, about[k].words) && !(is(i, e, "do") && i + 1 < e && is(i + 1, e, "i|you|with|here|this"))) {
                        snprintf(line, PLAN_LINE, "help %s", about[k].cmd ? about[k].cmd : low(i));
                        return 1;
                    }
        return 1;
    }
    return 0;
}

/* ---- what words settle without nl: pipes, files as targets, and commands that are seldom asked for ---- */

static int prints(const char *line) /* its output may go to a file */
{
    static const char *const names[] = { "ls", "cat", "find", "calc", "date", "cal", "alarm", "timer", "mail", "web", "search", "wifi", "apps", "mem", "help", "pwd", "tz", "ping", "grep", "head", "wc" };
    char cmd[12] = "";
    sscanf(line, "%11s", cmd);
    if (strchr(line, '>') || !strncmp(line, "mail new", 8) || !strncmp(line, "mail reply", 10) || !strncmp(line, "cal add", 7))
        return 0;
    for (size_t i = 0; i < COUNT(names); i++)
        if (!strcmp(cmd, names[i]))
            return 1;
    return 0;
}

struct guess { const char *act; int sure; };
static struct guess guess(int b, int e, const char *verb);

/* "save the list of files to list.txt", "write hello in a.txt": 1 a new line, 2 the one before was changed. */
static int to_file(int b, int e, struct plan *plan)
{
    char *line = plan->step[plan->n].line, name[WORDS_KEEP], real[WORDS_KEEP], text[PLAN_LINE];
    int verb = is(b, e, "save|write|put|store|export|keep|dump|add|append|send|copy"), at = -1, to;
    int own = is(b, e, "save|write|put|store|add|append|keep") && !is(b, e, "copy|send");
    if (!verb)
        return 0;
    for (int i = b + verb; i < e; i++)
        if (strchr(low(i), '.') && low(i)[0] != '.' && !strchr(low(i), '@') && !strstr(low(i), ".com") && !isdigit((unsigned char)*low(i)))
            at = i;
    if (at < 0)
        return 0;
    for (to = at; to > b && !is(to, e, "to|into|in|as|inside|on|at the end of"); to--)
        ;
    if (to < b + verb || at - to > 6)
        return 0;
    snprintf(name, sizeof name, "%.90s", t.text + t.w[at].at);
    int have = kind_of(name, strlen(name), real, 0), from = b + verb;
    if (have)
        snprintf(name, sizeof name, "%s", real);
    if (from == to || (to - from <= 3 && is(from, to, "it|that|this|them|the result|the results|the output|the answer|the list|that list|all that|all of it|everything|the page|this page|the text"))) {
        const char *last = plan->n ? plan->step[plan->n - 1].line : t.about->line;
        if (!prints(last))
            return 0;
        char *into = plan->n ? plan->step[plan->n - 1].line : line;
        if (into != last)
            snprintf(into, PLAN_LINE, "%s", last);
        size_t n = strlen(into);
        snprintf(into + n, PLAN_LINE - n, " > %s", name);
        return plan->n ? 2 : 1;
    }
    if (find_name(from, to, 0, text, NULL) && has(from, to, "files|lines|words|list") < 0 && !is(b, e, "write|append|add")) {
        for (int i = b; i < e; i++)
            t.w[i].used = 0;
        return 0; /* a copy or a move */
    }
    for (int i = b; i < e; i++)
        t.w[i].used = 0;
    struct guess g = guess(from, to, "show");
    int literal = is(from, to, "the word|the words|the text|the line|the sentence");
    if (!literal && !strstr("|none|add_note|music|video|pictures|", g.act) && g.sure >= 50 && line_for(g.act, from, to, plan) && prints(line) && !plan->step[plan->n].missing) {
        size_t n = strlen(line);
        snprintf(line + n, PLAN_LINE - n, " > %s", name);
        return 1;
    }
    plan->step[plan->n].missing = NULL;
    plan->step[plan->n].ask = 0;
    if (!own)
        return 0;
    from += literal;
    if (!join(text, sizeof text, from, to, 0))
        return 0;
    snprintf(line, PLAN_LINE, "echo %.140s %s %s", text, have ? ">>" : ">", name);
    return 1;
}

static int dotted(int b, int e, char *name) /* a file that is only on its way ("download x/map.txt and show the first lines of map.txt") */
{
    for (int i = b; i < e; i++)
        if (strchr(low(i), '.') && !strchr(low(i), '/') && low(i)[0] != '.') {
            snprintf(name, WORDS_KEEP, "%.*s", WORDS_KEEP - 1, t.text + t.w[i].at);
            return 1;
        }
    return 0;
}

static int settled(int b, int e, struct plan *plan)
{
    char *line = plan->step[plan->n].line, name[WORDS_KEEP];
    int first = b, i, k, v = 0, y, mo, d, done;
    peel(&first, e, polite);
    plan->step[plan->n].missing = NULL;
    plan->step[plan->n].ask = 0;
    for (i = b; i < e; i++)
        t.w[i].used = 0;
    if ((done = to_file(first, e, plan)))
        return done;
    /* lines and words of a file */
    if ((k = has(b, e, "how many|how long is|count|number of")) >= 0 && has(k, e, "words|lines|letters|characters|bytes|word|line|files|file|things") >= 0) {
        char place[WORDS_KEEP];
        snprintf(place, sizeof place, "%s", t.about->place);
        t.about->place[0] = '\0'; /* lines are in a file: "in it" is not the last folder here */
        int file = find_name(k, e, 'f', name, NULL) || (has(k, e, "files|things") < 0 && it(k, e, name, NULL) == 'f');
        snprintf(t.about->place, sizeof t.about->place, "%s", place);
        if (file) {
            strcpy(line, "wc");
            put_name(line, name);
            return 1;
        }
        if (has(k, e, "files|things") >= 0 && has(b, e, "size|big") < 0) {
            strcpy(line, "ls");
            if (find_name(k, e, 'd', name, NULL))
                put_name(line, name);
            strcat(line, " | wc");
            return 1;
        }
    }
    if ((k = has(b, e, "first|top")) >= 0 && (i = has(k, e, "lines|line")) >= 0 && i - k < 4 && (find_name(i, e, 'f', name, NULL) || dotted(i, e, name) || it(i, e, name, NULL) == 'f')) {
        for (int j = k + 1; j < i && !v; j++)
            number(j, i, &v);
        snprintf(line, PLAN_LINE, "head %d", v > 0 ? v : is(i, e, "line") ? 1 : 10);
        put_name(line, name);
        return 1;
    }
    if (has(b, e, "page by page|little by little|one page at a time") >= 0 && (find_name(b, e, 'f', name, NULL) || it(b, e, name, NULL) == 'f')) {
        strcpy(line, "cat");
        put_name(line, name);
        strcat(line, " | more");
        return 1;
    }
    /* the clock */
    if (is(first, e, "set|change|put|correct") && has(first, e, "date|clock|hour|time|day") >= 0 && has(first, e, "zone|timezone|timer|alarm|calendar|event|remind me|utc|gmt") < 0) {
        struct when w = { -1, 0, 0, -1, 0 };
        find_date(first, e, &w);
        find_time(first, e, &w, 1);
        if (w.days >= 0 || w.h >= 0) {
            size_t n = (size_t)snprintf(line, PLAN_LINE, "date");
            date_of(w.days, &y, &mo, &d);
            if (w.days >= 0)
                n += (size_t)snprintf(line + n, PLAN_LINE - n, " %04d-%02d-%02d", y, mo, d);
            if (w.h >= 0)
                snprintf(line + n, PLAN_LINE - n, " %d:%02d", w.h, w.m);
            return 1;
        }
    }
    static const struct { const char *all, *any, *line; int ask; } rare[] = { /* the first at the start, the second anywhere */
        { "sync|synchronize|update|fix|correct", "clock|the clock|the time|the date|the hour", "date sync", 0 }, /* not the zone: see settled() */
        { "log in|login|sign in|log me in|sign me in|connect|set up|setup|add", "telegram", "tg login", 0 },
        { "log out|logout|sign out|disconnect|log me out|sign me out", "telegram", "tg logout", 1 },
        { "log in|login|sign in|log me in|sign me in|set up|setup|add", "mail|email|gmail|mail account|email account", "mail login", 0 },
        { "send", "the mail i wrote|the email i wrote|my draft|the draft|that mail|that email|the mail now|the email now", "mail send", 0 },
        { "show|what is|what's|give me|print|see", "ssh key|public key", "ssh key", 0 },
        { "make|create|generate", "ssh key", "ssh key", 0 }, { "ssh key|public key", "", "ssh key", 0 },
        { "exit|quit|log out|logout|close picoos|leave picoos|goodbye picoos", "", "exit", 0 },
        { "show|help|list|tell me|give me|what", "all the commands|every command|all commands", "help all", 0 } };
    for (size_t j = 0; j < COUNT(rare); j++)
        if ((k = is(first, e, rare[j].all)) && (*rare[j].any ? has(first, e, rare[j].any) >= 0 : first + k == e)) {
            snprintf(line, PLAN_LINE, "%s", rare[j].line);
            plan->step[plan->n].ask = rare[j].ask;
            return 1;
        }
    if (has(b, e, "thread|whole conversation|full conversation|whole talk") >= 0 && has(b, e, "mail|email|message") >= 0) {
        v = which(b, e);
        snprintf(line, PLAN_LINE, "mail thread %d", v ? v : 1);
        return 1;
    }
    for (i = b; i < e; i++)
        if (!strncmp(low(i), "https://", 8) && (strstr(low(i), "youtu.be/") || strstr(low(i), "youtube.com/"))) {
            snprintf(line, PLAN_LINE, "yt %.200s", t.text + t.w[i].at);
            return 1;
        }
    return 0;
}

/* ---- several orders in one sentence ---- */

static int media_words(int b, int e);

/* The table gives the action; where the words themselves leave no doubt, they decide. */
static struct guess settle(int b, int e, struct guess g)
{
    static const char off[] = "stop|stops|cancel|delete|remove|kill|off|switch of|turn of|dont|don't|no|not|get rid|clear|disable|dismiss|shut|forget|silence|away|anymore|end|erase|quit|disconnect|disconnected|leave|drop|cut|offline|"
                              "turn off|unplug|lose|without|skip|scrap|nuke|unset|deactivate|abort|undo|rid|bye|ditch|unpair|unlink|shush|enough|wipe|never mind|nevermind|throw|finish|finished";
    char name[WORDS_KEEP], calc[PLAN_LINE], bars[40];
    int first = b, i, dir = -1, file = -1;
    long secs = 0;
#define SURE(what, percent) return (struct guess){ what, g.sure > percent && same(g.act, what) ? g.sure : percent }
    peel(&first, e, polite);
    if (first >= e)
        return (struct guess){ "none", 90 };
    int only = e - first;
    if (only == 1 && is(first, e, "nope|nah|yep|yeah|yes|no|thanks|bye|cool|nice|good|great|wow|lol|haha|sorry|why"))
        SURE("none", 95);
    if (only == 1 && calc_line(b, e, calc) && strpbrk(calc + 5, "+-*/"))
        SURE("calc", 90);
    if (has(b, e, "by the artist|by the band|by the singer") >= 0 && has(b, e, "video|videos|picture|pictures|photos") < 0)
        SURE("music", 88);
    if (has(b, e, "feel like listening to|in the mood for listening to|want to listen to|wanna listen to|like to listen to") >= 0)
        SURE("music", 90);
    if (has(b, e, "feel like watching|in the mood for watching|want to watch|wanna watch|like to watch") >= 0)
        SURE("video", 88);
    if (is(first, e, "how do i use|how to use|how can i use|how do you use|how does") && (!is(first, e, "how does") || is(e - 1, e, "work|works")) && only < 8 &&
        has(b, e, "alarm|timer|calc|calendar|mail|music|note|notes|ssh|wifi|share|find|grep|telegram|tz|run|web|search|pins|edit|cp|mv|ls|update|bt|brightness|pipes") >= 0)
        SURE("help", 90);
    if (has(b, e, "last command|previous command|same command|that command") >= 0 && !same(g.act, "help"))
        SURE("repeat", 85);
    if (has(b, e, "same music|same song|same video|same track|same one|that song again|last song|last video") >= 0 && has(b, e, "play|again|repeat|once more|put|watch|listen") >= 0)
        SURE("play_again", 88);
    if (is(first, e, "phone|call|text") && has(b, e, "telegram") >= 0)
        SURE("telegram", 85);
    if (is(first, e, "phone|call|ring|text|whatsapp|unlock|lock|cook|bake|order me|buy|purchase|drive|take a photo|take a picture|take a selfie|take a pic") && !is(first, e, "call it|ring me|call me") && !(is(first, e, "ring") && has(b, e, "at|in") >= 0))
        SURE("none", 90);
    if (has(b, e, "sms|whatsapp|txt message|text message") >= 0 && has(b, e, "note|file|find|search") < 0)
        SURE("none", 90);
    for (i = b; i < e; i++)
        t.w[i].used = 0;
    /* time */
    int in = find_span(b, e, &secs);
    struct when w = { -1, 0, 0, -1, 0 };
    int at = 0;
    if (!in) {
        find_time(b, e, &w, 0);
        at = w.h >= 0;
    }
    for (i = b; i < e; i++)
        t.w[i].used = 0;
    int timer = has(b, e, "timer|timers|countdown") >= 0, alarm = has(b, e, "alarm|alarms") >= 0, no = has(b, e, off) >= 0;
    if (is(first, e, "timer") && in)
        SURE("timer", 95);
    if (is(first, e, "alarm") && at && !no)
        SURE("alarm", 95);
    if (timer && !alarm && in && !no && !same(g.act, "add_note") && !same(g.act, "web_search"))
        SURE("timer", 92);
    if (alarm && !timer && at && !no && !same(g.act, "add_note") && !same(g.act, "web_search") && !same(g.act, "add_event"))
        SURE("alarm", 90);
    if (is(first, e, "remind me|wake me|remember me|ring me|ring|buzz me|alert me|warn me|notify me|call me|tell me|give me a heads up|heads up") && (in || at) && !same(g.act, "add_event"))
        SURE(in ? "timer" : "alarm", 90);
    if (has(b, e, "be up|get up|wake up|up at|up by") >= 0 && at && !no && !same(g.act, "add_event") && !same(g.act, "add_note") && has(b, e, "i|me|gotta|must|need") >= 0)
        SURE("alarm", 85);
    if ((same(g.act, "list_alarms") || same(g.act, "timer") || same(g.act, "alarm") || same(g.act, "none")) && timer != alarm && !no && is(first, e, "set|start|make|create|new|add|put|a|an|give me|another|timer|alarm") && has(b, e, "my|show|list|what|which|all") < 0)
        SURE(timer ? "timer" : "alarm", 80);
    if (timer && !alarm && (same(g.act, "alarm") || same(g.act, "stop_alarm")))
        g.act = same(g.act, "alarm") ? "timer" : "stop_timer";
    if (alarm && !timer && (same(g.act, "timer") || same(g.act, "stop_timer")))
        g.act = same(g.act, "timer") ? "alarm" : "stop_alarm";
    if ((same(g.act, "stop_alarm") || same(g.act, "stop_timer")) && !no)
        g.act = has(b, e, "what|which|any|do i|show|list|see|my alarms|my timers|is there|are there|have") >= 0 ? "list_alarms" : same(g.act, "stop_alarm") ? "alarm" : "timer";
    if (same(g.act, "run_program") && is(first, e, "i'm|im|i am|he|she|we|they|my") && has(b, e, "game|program|script|code") < 0 && !strchr(low(e - 1), '.'))
        SURE("none", 50);
    if (is(first, e, "time me|time this|time how|time my") || has(b, e, "stopwatch|stop watch|chronometer") >= 0)
        SURE("stopwatch", 90);
    if (same(g.act, "date") && has(b, e, "time|day|date|hour|hours|clock|month|year|week|when|late|today's|today") < 0)
        SURE("none", 50);
    if (same(g.act, "date") && is(first, e, "i|im|i'm|we|he|she|my|they|it was|it is") && has(b, e, "what|know|tell|date|clock|see") < 0)
        SURE("none", 50);
    if (same(g.act, "sound_forget") && !no)
        g.act = "sound_connect";
    if (same(g.act, "keyboard_forget") && !no)
        g.act = "keyboard_connect";
    if (same(g.act, "wifi_off") && !no)
        g.act = "wifi_state";
    if (has(b, e, "lowest|minimum|darkest|dimmest|brightest|maximum|highest") >= 0 && has(b, e, "screen|brightness|light|display") >= 0)
        SURE("set_brightness", 88);
    if (has(b, e, "ip|ip address") >= 0 && !same(g.act, "ping") && !same(g.act, "ssh"))
        SURE("wifi_state", 85);
    if (is(first, e, "ping") && only > 1 && only < 4)
        SURE("ping", 90);
    if (is(b, e, "hook me up to|get me on|hop on|connect me to") && only < 9 && has(b, e, "server|ssh|keyboard|headphones|speaker|earbuds") < 0 && !same(g.act, "ssh"))
        SURE("wifi_join", 75);
    for (i = b; i < e; i++) { /* "is github.com up" */
        const char *s = low(i);
        if (strchr(s, '.') && !strchr(s, '@') && (strstr(s, ".com") || strstr(s, ".org") || strstr(s, ".net") || strstr(s, ".io") || isdigit((unsigned char)*s)) &&
            is(first, e, "is|ping|check|does|see if|test|check if") && has(b, e, "up|down|alive|answer|answers|answering|respond|responds|responding|reachable|online|working|works|there|ping") >= 0)
            SURE("ping", 90);
    }
    /* files */
    int has_file = find_name(b, e, 'f', name, &file), has_dir = find_name(b, e, 'd', name, &dir);
    for (i = b; i < e; i++)
        t.w[i].used = 0;
    if (has_file && !strchr(low(file), '.') && has(b, e, "file") < 0 && is(file, e, "notes"))
        has_file = 0; /* "my notes" are those of note */
    int copy = has(b, e, "copy|duplicate|clone|back up|backup|cp") >= 0;
    if (has(b, e, "phone|mobile|iphone|android|cellphone") >= 0 && (has_file || has(b, e, "file|files|photo|photos|send|share|transfer|move|pass|pictures|upload|it|that") >= 0) && !same(g.act, "add_note") &&
        !same(g.act, "web_search") && !same(g.act, "keyboard_connect") && !same(g.act, "none") && !same(g.act, "find_text"))
        SURE("share", 88);
    if (has_file && has_dir && file < dir && is(first, e, "move|put|shift|throw|stick|drop|place|bring|take|transfer|chuck|copy|duplicate|clone|stash|get|toss|send|save|shove|pop|store|back up"))
        SURE(copy ? "copy_file" : "rename_file", 90);
    if (has_file && (same(g.act, "none") || g.sure < 60)) {
        if (has(b, e, "edit|fix|change|modify|correct|tweak|write|update|add") >= 0)
            SURE("edit_file", 75);
        if (has(b, e, "delete|remove|erase|trash|nuke|bin|kill|get rid|rm|wipe") >= 0)
            SURE("delete_file", 75);
        if (is(first, e, "open|show|read|see|view|display|print|what"))
            SURE("read_file", 75);
    }
    if (has_file && has_dir && file < dir && (same(g.act, "go_folder") || same(g.act, "none") || same(g.act, "rename_file")) && has(b, e, "should|goes|belongs|belong|must|needs|has|want|move|moved|to|into") >= 0)
        SURE("rename_file", 88);
    if (has_file && same(g.act, "edit_file") && is(first, e, "what|what's|whats|show|read|see|which|tell me"))
        SURE("read_file", 85);
    if (is(first, e, "call it|name it|rename it") && only > 2 && !same(g.act, "make_folder"))
        SURE("rename_file", 88);
    if (has_dir && is(first, e, "go to|go into|go inside|go in|enter|move to|jump to|jump into|hop into|hop in|switch to|cd|get into|get in|open|step into|dive into") && !has_file && !same(g.act, "go_folder"))
        SURE("go_folder", 90);
    if (is(first, e, "go|jump|hop|step|move|get|dive|pop") && has(b, e, "in it|into it|inside it|in there|there|inside") >= 0 && only < 6 && !has_file)
        SURE("go_folder", 90);
    if (has(b, e, "for writing|for editing|to edit it|to write in it|and edit it|so i can edit|so i can write") >= 0 && !same(g.act, "write_mail"))
        SURE("edit_file", 85);
    int shown = is(first, e, "show it|open it|read it|show that|display it|print it|show me it|let me see it|see it|view it|show this|read that|open that");
    if (shown && (first + shown == e || is(first + shown, e, "to me|again|now|on the screen|on screen|here|please|out loud|too")))
        SURE("read_file", 85);
    if ((same(g.act, "where_folder") || same(g.act, "find_text")) && has(b, e, "in|inside") >= 0 && has_dir)
        SURE("list_files", 90);
    if (same(g.act, "open_notes") && has(b, e, "file") >= 0 && has_file)
        g.act = "read_file";
    if (has_file && file > first + 1 && is(first, e, "look for|find|search|search for|find me") && has(b, e, "in|inside") >= 0 && has(b, e, "the file|my file") < 0)
        SURE("find_text", 85);
    if (same(g.act, "read_file") || same(g.act, "open_site")) {
        if (has_file)
            SURE("read_file", 90);
        if (has_dir)
            SURE(is(first, e, "open|enter|go") ? "go_folder" : "list_files", 90);
    }
    /* the web and the players */
    if (is(first, e, "google|search google for|search the web|search the internet|search online"))
        SURE("web_search", 90);
    if (same(g.act, "find_text") && has(b, e, "artist|song|songs|album|albums|playlist|singer|band") >= 0 && has(b, e, "my|note|notes|file|files|wrote|did i") < 0)
        g.act = "music";
    static const char mine[] = "my|mine|note|notes|file|files|folder|wrote|write|written|saved|document|documents|here|i|word|words|text|computer|disk|inside";
    if ((same(g.act, "find_text") || same(g.act, "none")) && is(first, e, "search|look for|look up|find|check") && has(b, e, mine) < 0 && only > 1 && !media_words(first, e))
        SURE(has_file ? "find_text" : is(first, e, "check") ? g.act : "web_search", 80);
    if (same(g.act, "web_search") && is(first, e, "search|look up|find"))
        g.sure = g.sure > 80 ? g.sure : 80;
    if (same(g.act, "find_text") && has(b, e, "web|internet|online|google") >= 0)
        g.act = "web_search";
    snprintf(bars, sizeof bars, "|%s|", g.act);
    if (media_words(first, e) && (g.sure < 40 || !strstr("|play_again|video|music|pictures|run_program|repeat|open_site|", bars)) && !same(g.act, "play_again"))
        SURE(has(b, e, "pictures|photos|images|pics") >= 0 ? "pictures" : has(b, e, "video|videos|youtube|clips") >= 0 ? "video" : "music", 80);
    if ((same(g.act, "none") || g.sure < 60) && is(first, e, "put|put on|throw on|blast|queue") && !has_file && !has_dir && only > 1 && only < 8 && has(b, e, "in|into|to|calendar|note|notes|brightness|screen|volume|alarm|timer") < 0)
        SURE("music", 70);
    if (is(first, e, "what|what's|whats|how much|calculate|compute|calc") && !has_file && !same(g.act, "date") && !same(g.act, "calendar") && !same(g.act, "web_search") && calc_line(b, e, calc) && strpbrk(calc + 5, "+-*/"))
        SURE("calc", 90);
    if (same(g.act, "none") && has(b, e, "what|what's|whats|how much|is|times|plus|minus") >= 0 && calc_line(b, e, calc))
        SURE("calc", 80);
#undef SURE
    return g;
}

static struct guess guess(int b, int e, const char *verb)
{
    struct nl_guess g;
    size_t n = 0;
    t.part[0] = '\0';
    if (verb)
        n = (size_t)snprintf(t.part, sizeof t.part, "%s ", verb);
    for (int i = b; i < e && n + 1 < sizeof t.part; i++)
        n += (size_t)snprintf(t.part + n, sizeof t.part - n, "%s%s", i > b ? " " : "", low(i));
    nl_guess(t.part, &g);
    struct guess best = { g.name, g.percent };
    return verb ? best : settle(b, e, best);
}

static const char verbs[] = "play|set|make|create|open|show|delete|remove|erase|copy|move|rename|start|search|find|write|send|check|turn|connect|remind|wake|add|put|note|read|list|run|go|clear|"
                            "update|download|look|watch|listen|take|save|share|ping|calculate|stop|cancel|edit|reply|answer|pair|disconnect|dim|increase|decrease|raise|lower|join|log|tell|give|"
                            "what|what's|how|who|when|where|which|is|do|am|google|get|see|forget|remember|launch|execute|install|measure|wipe|clean|switch|bring|use|begin|visit|print|display|back|enter|repeat|once|schedule|change|call it|name it|jump|hop|pop|throw|stick|mark|pull|drop|shift|duplicate|kill|nuke|blast|queue|google|whats|hows|gimme|fix|tweak|mail|email|text|time|empty|count|sync|bump|brighten|darken|louder|step|back up|chuck|toss";

/* Do the words themselves say that something is to be played or shown from the web? */
static int media_words(int b, int e)
{
    if (has(b, e, "calendar|agenda|note|notes|alarm|timer|brightness|reminder") >= 0)
        return 0;
    static const char things[] = "video|videos|song|songs|music|album|albums|playlist|artist|pictures|photos|images|pics|clips|youtube|playlists";
    if (is(b, e, "play|listen to|put on|watch"))
        return e - b > 1 && !is(b + 1, e, "it|that|again|the last");
    if (is(b, e, "throw on|blast|queue up|stream") && e - b > 1)
        return 1;
    return is(b, e, "put|gimme|find|find me|search|search for|look for|show me|show|get me|give me") && has(b, e, things) >= 0 && has(b, e, "my|notes|note|file|files|folder|it|again") < 0 && !is(b, e, "show me the|show the");
}

/* Where the order that starts at b ends (its last word + 1), and where the next one starts. */
static int cut(int b, int e, int *next, struct guess *left, struct guess *right)
{
    static const char texts[] = "|add_note|web_search|music|video|pictures|find_text|add_event|calc|";
    for (int j = b + 1; j < e; j++) {
        int k = is(j, e, "but first|but before that|and|then|after that|afterwards|also|after you|after|once you"), comma = t.w[j - 1].stop;
        if (!k && !comma)
            continue;
        int from = j, verb, strong = comma || is(j, e, "but first|but before that|then|after that|afterwards|after you|once you") || (j + 1 < e && is(j, e, "and") && is(j + 1, e, "then|also|after"));
        peel(&from, e, "but first|but before that|and|then|after that|afterwards|also|after you|once you|after|next|finally|please");
        int bare = from;
        if (is(bare, e, "if"))
            strong = 1;
        peel(&from, e, polite);
        if (from >= e)
            continue;
        struct guess l = guess(b, j, NULL), r = guess(from, e, NULL);
        char key[40];
        snprintf(key, sizeof key, "|%s|", l.act);
        int words = strstr(texts, key) != NULL, note = same(l.act, "add_note");
        verb = is(from, e, verbs);
        long secs;
        peel(&bare, e, "another one|another|one more|a second one|one");
        int time = is(bare, e, "at|in|for") && bare + 1 < e;
        char name[WORDS_KEEP];
        *next = from;
        *left = l;
        *right = r;
        if (same(l.act, "alarm") || same(l.act, "stop_alarm") || same(l.act, "timer")) { /* "and again 6:45", "and set a new one for 8:15" */
            struct when w = { -1, 0, 0, -1, 0 };
            int f = from;
            peel(&f, e, "again|at");
            find_time(from, e, &w, 0);
            for (int i = from; i < e; i++)
                t.w[i].used = 0;
            if (w.h >= 0 && (f > from || has(from, e, "one|another") >= 0) && has(from, e, "remind|calendar") < 0) {
                *right = (struct guess){ "alarm", 90 };
                *next = f;
                return j;
            }
        }
        int into = is(from, e, "save|write|put|store|export|dump") && has(from, e, "it|that|them|the result|the results|the output|the answer|the list|this") >= 0;
        for (int f = from; into && f < e; f++)
            if (strchr(low(f), '.'))
                return j; /* "... and save it in list.txt" */
        if (is(b, e, "save|write|store|append|add|put") && !strong && !verb)
            continue; /* the text of a file */
        if (is(from, e, "save the date|mark the date|note the date|show me images|show me pictures|show me photos|show me videos|show me pics|show me some pictures|show me some photos") && e - from <= 4 && !same(l.act, "music") && !same(l.act, "video"))
            continue; /* it belongs to what was said before */
        if ((same(l.act, "alarm") || same(l.act, "timer")) && is(from, e, "wake me|remind me|ring me|tell me|alert me|set it|set something|set an alarm|set the alarm|set a timer")) {
            struct when w = { -1, 0, 0, -1, 0 };
            long some;
            int timed = find_span(from, e, &some);
            if (!timed)
                find_time(from, e, &w, 0);
            for (int i = b; i < e; i++)
                t.w[i].used = 0;
            if (!timed && w.h < 0 && has(from, e, "the time|time is it|time it is|the date|the hour") < 0)
                continue; /* "i must be up at 7, wake me" */
        }
        { /* the same for two files, or into two folders */
            struct guess all = guess(b, e, NULL);
            char one[WORDS_KEEP], two[WORDS_KEEP];
            int p1 = -1, p2 = -1, f1 = find_name(b, j, 'f', one, &p1), f2 = find_name(from, e, 'f', two, &p2);
            for (int i = b; i < e; i++)
                t.w[i].used = 0;
            if (k && f1 && f2 && p1 == j - 1 && p2 <= from + 1 && !verb && (same(all.act, "share") || same(all.act, "read_file") || same(all.act, "edit_file") || same(all.act, "copy_file") || (same(all.act, "rename_file") && has(from, e, "into|to|in|inside|there") >= 0 && find_name(b, e, 'd', one, NULL)))) {
                for (int i = b; i < e; i++)
                    t.w[i].used = 0;
                *left = *right = all;
                return j;
            }
            int d1 = find_name(b, j, 'd', one, &p1), d2 = find_name(from, e, 'd', two, &p2);
            for (int i = b; i < e; i++)
                t.w[i].used = 0;
            if (k && f1 && d1 && d2 && !f2 && p1 >= j - 2 && p2 <= from + 2 && !verb && same(all.act, "copy_file")) {
                *left = *right = all;
                return j;
            }
        }
        if (is(from, e, "count|how many|show me how many|tell me how many|say how many|see how many|show how many") && has(from, e, "lines|words|characters|files") >= 0) {
            *right = (struct guess){ "read_file", 90 }; /* settled() makes it */
            return j;
        }
        if (is(from, e, "put it there|put it in there|put it inside|put it into|put it in|save it as|save it there") && same(l.act, "copy_file"))
            continue;
        if (has(b, e, "lines and words|words and lines|lines and characters|words and characters") >= 0 && k && is(from, e, "words|lines|characters"))
            continue;
        if (is(b, j, "open youtube|open spotify|open pinterest|open google|go to youtube|go to google|go to pinterest|on youtube|open the browser"))
            continue; /* one order: "open youtube and search for cats" */
        long secs2;
        if (find_span(b, j, &secs2) && is(j - 1, j, "hour|hours|h|minute|minutes|min|mins") && find_span(from, e, &secs2) && has(from, e, "timer|alarm|another|remind me") < 0) {
            for (int i = b; i < e; i++)
                t.w[i].used = 0;
            continue; /* "one hour and twenty minutes" */
        }
        for (int i = b; i < e; i++)
            t.w[i].used = 0;
        for (int f = b; is(b, j, "save|write|store|append|add|put|export") && verb && r.sure >= 80 && f < j; f++)
            if (strchr(low(f), '.'))
                return j; /* "save the list in list.txt and share it" */
        if (same(l.act, "none") || l.sure < 40)
            continue;
        /* the same order said for a second thing */
        if ((same(l.act, "alarm") || same(l.act, "timer")) && time && (isdigit((unsigned char)*low(bare + 1)) || number_word(low(bare + 1), (size_t)t.w[bare + 1].len) > 0 || is(bare + 1, e, "half|quarter|a|an|noon"))) {
            *right = (struct guess){ span(bare + 1, e, &secs) ? "timer" : "alarm", l.sure };
            *next = bare;
            return j;
        }
        if (comma && !k && same(l.act, r.act) && !is(b, j, verbs) && strstr("|brighter|darker|set_brightness|sound_connect|sound_forget|keyboard_connect|wifi_state|wifi_off|clear_screen|stop_alarm|stop_timer|list_files|", key))
            continue; /* "it is night, lower the light" */
        if (is(from, e, "open it|visit it|open the site|open the page|open that") && same(l.act, "ping")) {
            *right = (struct guess){ "open_site", 90 };
            return j;
        }
        if (comma && !k && !verb && !is(from, e, "one more|another"))
            continue; /* "new folder, recipes" */
        if (same(l.act, "make_folder") && !verb && has(b, j, "folders|directories") >= 0) {
            *right = l;
            return j;
        }
        if (strstr("|share|read_file|edit_file|run_program|delete_file|", key) && !verb && e - from < 7) {
            int kind = find_name(from, e, 0, name, NULL);
            if (kind && !same(l.act, "delete_file")) {
                *right = l;
                return j;
            }
            if (kind)
                continue;
        }
        if (same(l.act, "calc") && strong + (k > 0) > 0 && calc_line(b, j, t.part) && calc_line(from, e, t.part) && (is(j, e, "and also|also|then|and then") || comma || is(from, e, "what|how|whats|what's"))) {
            *right = l;
            return j;
        }
        int stop = from; /* "remove the alarm and the timer, i am on holiday" */
        while (stop < e - 1 && !t.w[stop].stop)
            stop++;
        if (!verb && !words && stop + 1 - from <= 4 && is(from, e, "the|my|a|also")) { /* "cancel the timer and the alarm" */
            int first = b;
            char lead[40];
            peel(&first, j, polite);
            snprintf(lead, sizeof lead, "%.38s", low(first));
            struct guess again = guess(from, stop + 1, lead);
            if (!same(again.act, "none") && again.sure >= 45 && !same(again.act, l.act)) {
                *right = again;
                return j;
            }
        }
        if (media_words(from, e) || (is(from, e, "pictures|photos|videos|songs|music|images|pics") && media_words(b, j))) {
            *right = (struct guess){ is(from, e, "pictures|photos|images|pics") || has(from, e, "pictures|photos|images|pics") >= 0 ? "pictures" : has(from, e, "video|videos|youtube|clips") >= 0 ? "video" : "music", 85 };
            return j;
        }
        if (is(from, e, "remind me|wake me") && (note || same(l.act, "none"))) {
            long some;
            struct when w = { -1, 0, 0, -1, 0 };
            int timed = find_span(from, e, &some);
            if (!timed)
                find_time(from, e, &w, 0);
            for (int f = from; f < e; f++)
                t.w[f].used = 0;
            if (timed || w.h >= 0) {
                *right = (struct guess){ timed ? "timer" : "alarm", 90 };
                return j;
            }
        }
        if (has(from, e, "it") >= 0 && has(from, e, "file|folder|phone|what time is it|what day is it|what time it is|what day it is") < 0) { /* "my keyboard, is it connected" */
            struct guess all = guess(b, e, NULL);
            static const char files[] = "|read_file|edit_file|delete_file|copy_file|rename_file|run_program|share|make_folder|go_folder|list_files|download|";
            char it_is[40];
            snprintf(it_is, sizeof it_is, "|%s|", l.act);
            if (!strstr(files, it_is) && same(all.act, l.act) && !same(l.act, "play_again") && !same(r.act, "repeat"))
                continue;
        }
        if (same(r.act, "none") || r.sure < 40 || (!verb && !(strong && r.sure >= 70) && r.sure < 90))
            continue;
        if (is(from, e, "name it|call it|rename it|named") && (same(l.act, "copy_file") || same(l.act, "make_folder") || same(l.act, "edit_file")))
            continue; /* one order: "copy a.txt and name it b.txt" */
        if (note && !(strong && r.sure >= 85) && !(r.sure >= 60 && (is(from, e, "play|open|search|show|clear") || has(from, e, "alarm|timer|calendar|file|folder|mail|email|screen|wifi|music|video|notes|headphones|brightness|stopwatch|song|jazz|report.txt") >= 0)))
            continue;
        if (words && !note && !strong && r.sure < 55)
            continue;
        if (same(l.act, r.act) && has(from, e, "it|that|something|one") >= 0 && has(from, e, "another|new|second") < 0 && (same(l.act, "add_event") || same(l.act, "alarm") || same(l.act, "timer") || same(l.act, "add_note") || same(l.act, "edit_file") || same(l.act, "download")))
            continue; /* "i have a meeting on monday, put it in the calendar" */
        return j;
    }
    return 0;
}

static void keep(char *to, const char *s) { snprintf(to, WORDS_KEEP, "%s", s); }

/* What the line leaves behind for "it" in the next one. */
static void remember(const char *line)
{
    struct words_about *a = t.about;
    char cmd[12] = "", one[WORDS_KEEP] = "", two[WORDS_KEEP] = "";
    sscanf(line, "%11s %95s %95s", cmd, one, two);
    if (same(cmd, "yt") || same(cmd, "music") || same(cmd, "pins"))
        keep(a->media, line);
    if (same(cmd, "note") && *one)
        keep(a->text, line + 5);
    if (same(cmd, "brightness") && atoi(one))
        a->brightness = atoi(one);
    a->source[0] = '\0';
    if (*one && (same(cmd, "mkdir") || same(cmd, "cd") || same(cmd, "ls")))
        keep(a->place, one);
    if (*two && (same(cmd, "cp") || same(cmd, "mv")) && two[strlen(two) - 1] == '/')
        snprintf(a->place, sizeof a->place, "%.*s", (int)strlen(two) - 1, two);
    if (same(cmd, "cp"))
        keep(a->file, *two && two[strlen(two) - 1] != '/' ? two : one), keep(a->source, one);
    else if (same(cmd, "mv") && *two) {
        size_t n = strlen(two);
        if (two[n - 1] == '/')
            snprintf(a->file, sizeof a->file, "%.40s%.50s", two, one);
        else
            keep(a->file, two);
    } else if (*one && (same(cmd, "cat") || same(cmd, "edit") || same(cmd, "mkdir") || same(cmd, "run") || same(cmd, "share") || same(cmd, "rm") || same(cmd, "ls") || same(cmd, "get")))
        keep(a->file, same(cmd, "get") && strrchr(one, '/') ? strrchr(one, '/') + 1 : one);
    const char *into = strrchr(line, '>');
    if (into && into[1] == ' ')
        keep(a->file, into + 2);
    keep(a->line, line);
}

void words_remember(struct words_about *about, const char *line)
{
    t.about = about;
    remember(line);
}

static void order(int b, int e, struct guess g, struct plan *plan)
{
    int first = b, k;
    for (k = b; k < e; k++)
        t.w[k].used = 0;
    peel(&first, e, polite);
    if (first == e || plan->n == PLAN_MOST)
        return;
    if (plan->n && (k = is(first, e, "how much|how many|what is it|what's that|tell me")) && first + k == e)
        return; /* "(12+8) times 3, how much" */
    k = settled(b, e, plan);
    if (k) {
        if (k == 1)
            plan->step[plan->n++].sure = 95;
        remember(plan->step[plan->n - 1].line);
        return;
    }
    if (same(g.act, "none") || g.sure < 30 || !line_for(g.act, b, e, plan) || (g.sure < 45 && plan->step[plan->n].missing))
        return;
    if (has(b, e, "page by page") >= 0 && prints(plan->step[plan->n].line))
        strcat(plan->step[plan->n].line, " | more");
    char *line = plan->step[plan->n].line;
    if (plan->n) { /* "copy a.txt and b.txt into work": the place belongs to both */
        struct step *was = &plan->step[plan->n - 1];
        const char *place = strrchr(line, ' ');
        size_t end = strlen(line);
        char *own = strstr(was->line, "-copy");
        if (place && line[end - 1] == '/' && !strncmp(line, was->line, 3) && ((own && !strncmp(line, "cp ", 3)) || (was->missing && !strncmp(line, "mv ", 3)))) {
            if (!was->missing && (own = strrchr(was->line, ' ')))
                *own = '\0';
            snprintf(was->line + strlen(was->line), PLAN_LINE - strlen(was->line), "%s", place);
            was->missing = NULL;
        }
        if (!strncmp(was->line, "ping ", 5) && same(g.act, "open_site") && has(b, e, "it|that|the site|the page") >= 0)
            snprintf(line, PLAN_LINE, "web %.200s", was->line + 5);
    }
    plan->step[plan->n].sure = g.sure;
    if (plan->n && (!strcmp(line, "music it") || !strcmp(line, "yt it") || !strcmp(line, "music that") || !strcmp(line, "yt that") || !strcmp(line, "pins them")))
        return; /* "i feel like some jazz, play it" */
    if (plan->n && !strcmp(line, plan->step[plan->n - 1].line) && !same(g.act, "repeat") && !same(g.act, "play_again"))
        return; /* the same thing said twice */
    if (!plan->step[plan->n].missing)
        remember(line);
    plan->n++;
}

void words_plan(const char *sentence, struct words_about *about, struct plan *plan)
{
    memset(plan, 0, sizeof *plan);
    t.about = about;
    take_apart(sentence);
    int b = 0, e = t.n;
    struct guess left = { "none", 0 }, right = { "none", 0 }, first = { "none", 0 };
    int known = 0, turned = 0;
    if (!e)
        return;
    while (b < e && plan->n < PLAN_MOST) {
        int next = e, end = cut(b, e, &next, &left, &right);
        if (!end) {
            order(b, e, known ? first : guess(b, e, NULL), plan);
            break;
        }
        order(b, end, known ? first : left, plan);
        struct guess whole = guess(next, e, NULL);
        first = right;
        turned |= is(end, e, "but first|but before that|after you|once you") > 0;
        known = !same(right.act, whole.act) || right.sure > whole.sure; /* it leaned on the order before it */
        b = next;
    }
    if (turned && plan->n == 2) { /* "do a, but first b" */
        struct step first_one = plan->step[1];
        plan->step[1] = plan->step[0];
        plan->step[0] = first_one;
    }
}
