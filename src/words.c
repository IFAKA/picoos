/* See words.h. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "words.h"

#define COUNT(a) (sizeof(a) / sizeof *(a))
#define MAX 256 /* of a sentence; the rest is not looked at */

void words_tidy(char *s)
{
    char *to = s;
    for (char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        int first = to == s || to[-1] == ' ', last = !p[1] || p[1] == ' ' || (ispunct((unsigned char)p[1]) && (!p[2] || p[2] == ' '));
        if (!strncmp(p, "\xE2\x80\x99", 3)) { /* a curly ' */
            *to++ = '\'';
            p += 2;
        } else if (!strncmp(p, "\xC3\x97", 2)) {
            *to++ = 'x';
            p++;
        } else if ((last && strchr(".,!?;:", c)) || c == '"' || (c == ' ' && first)) {
            continue;
        } else if (c == ',' && isdigit((unsigned char)p[1])) {
            continue; /* 1,000 */
        } else if (c == '-' && !first && isalpha((unsigned char)p[1])) {
            *to++ = ' '; /* 10-minute */
        } else {
            *to++ = (char)tolower(c);
        }
    }
    while (to > s && to[-1] == ' ')
        to--;
    *to = '\0';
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

/* ---- what to play or look for ---- */

enum { NONE, VIDEO, SONG, ALBUM, ARTIST, PLAYLIST, PICTURE };
static const char *const commands[] = { "", "yt", "music", "music album", "music artist", "music playlist", "pins" };

int words_media(const char *sentence, char *line, size_t size)
{
    static const char *const polite[] = { "please", "hey", "ok", "okay", "can you", "could you", "would you", "i want to", "i wanna",
                                          "i'd like to", "i would like to", "let me", "let's", "open youtube and", "go to youtube and" };
    static const char *const players[] = { "play me", "play", "listen to", "hear", "put on" };
    static const char *const finders[] = { "search for", "search", "find me", "find", "look for", "look up", "show me", "show", "give me",
                                           "get me", "open", "see" };
    static const char *const small[] = { "a", "an", "the", "some", "any", "me", "for", "more" };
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
                  { "pictures", PICTURE, 0 }, { "photo", PICTURE, 1 }, { "photos", PICTURE, 0 }, { "image", PICTURE, 1 }, { "images", PICTURE, 0 } };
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
        return 0;
    }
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
    if ((r = skip(s, "something by")) || (r = skip(s, "anything by")) || (r = skip(s, "something from")) || (r = skip(s, "anything from"))) {
        s = r;
        kind = SONG;
    }
    for (const char *w = s; *w && !place && !play; w = next_word(w))
        if (skip(w, "trailer")) /* "the trailer of dune": searched whole */
            place = VIDEO;
    const char *at = s, *after = NULL;
    for (const char *w = s; !kind && *w; w = next_word(w))
        for (size_t i = 0; i < COUNT(kinds) && !kind; i++) {
            after = skip(w, kinds[i].word);
            if (!after || (kinds[i].loose && w == s && *after && !article && !skip_any(after, joins, COUNT(joins))))
                continue;
            if (kinds[i].loose && w != s && *after && !skip_any(after, joins, COUNT(joins)))
                continue;
            kind = kinds[i].kind;
            at = w;
        }
    if (!play) {
        if (!kind && !place)
            return 0;
        for (const char *w = s; *w && !place; w = next_word(w))
            if (skip_any(w, mine, COUNT(mine)))
                return 0; /* one's own files, not the web */
    }
    size_t n = (size_t)snprintf(line, size, "%s", commands[place && (!kind || (place == VIDEO && kind != PLAYLIST)) ? place : kind ? kind : SONG]);
    size_t before = kind && after ? (size_t)(at - s) : 0;
    if (kind && after) {
        r = skip_any(after, joins, COUNT(joins));
        if (kind == SONG && before) { /* "rock songs from the 80s" is searched whole */
            before = 0;
        } else {
            if (before)
                n = add_words(line, n, size, s, before - 1);
            s = !r || (before && !skip(after, "about") && !skip(after, "of") && !skip(after, "on")) ? after : r;
        }
    }
    add_words(line, n, size, s, strlen(s));
    return 1;
}

/* ---- numbers and times ---- */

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

void words_numbers(const char *s, char *out, size_t size)
{
    size_t n = 0;
    long sum = -1;
    int room = 0; /* what may still be added to sum: below 10, below 100 */
    out[0] = '\0';
    for (s += strspn(s, " ");; s = next_word(s)) {
        size_t w = strcspn(s, " ");
        int v = w ? number_word(s, w) : -1;
        if (v >= 100 && sum >= 0) {
            sum *= v;
            room = 100;
            continue;
        }
        if (v > 0 && v < room && sum >= 0) {
            sum += v;
            room = v >= 20 ? 10 : 0;
            continue;
        }
        if (room == 100 && w == 3 && !strncmp(s, "and", 3)) {
            const char *b = next_word(s);
            if (number_word(b, strcspn(b, " ")) > 0)
                continue;
        }
        if (sum >= 0 && n < size)
            n += (size_t)snprintf(out + n, size - n, "%s%ld", n ? " " : "", sum);
        sum = v;
        room = v >= 100 ? 100 : v >= 20 ? 10 : 0;
        if (!w)
            break;
        if (v < 0 && n < size)
            n += (size_t)snprintf(out + n, size - n, "%s%.*s", n ? " " : "", (int)w, s);
    }
}

static int digits(const char *w) /* a whole word of digits, or -1 */
{
    size_t n = strspn(w, "0123456789");
    return n && n < 5 && (!w[n] || w[n] == ' ') ? atoi(w) : -1;
}

int words_time(const char *sentence, int *hour, int *minute)
{
    char text[MAX];
    int h = -1, m = 0, later = 0, early = 0;
    words_numbers(sentence, text, sizeof text);
    const char *one = "", *two = ""; /* the words before */
    for (const char *w = text; *w; two = one, one = w, w = next_word(w)) {
        int a, b, v = digits(w), was = digits(one);
        const char *p = w + strspn(w, "0123456789:.");
        if (!strncmp(p, "pm", 2) || !strncmp(p, "p.m", 3) || skip(w, "evening") || skip(w, "afternoon") || skip(w, "tonight") || skip(w, "night"))
            later = 1;
        if (!strncmp(p, "am", 2) || !strncmp(p, "a.m", 3) || skip(w, "morning"))
            early = 1;
        if (skip(w, "noon") || skip(w, "midday"))
            h = 12;
        else if (skip(w, "midnight"))
            h = 0;
        if (skip(w, "past") || skip(w, "to") || skip(w, "after")) {
            const char *left = skip(one, "minutes") ? two : one;
            int off = skip(left, "half") ? 30 : skip(left, "quarter") ? 15 : digits(left), next = digits(next_word(w));
            if (next < 0)
                next = atoi(next_word(w)); /* 6pm */
            if (off > 0 && off < 60 && next > 0 && next < 24) {
                h = skip(w, "to") ? (next == 1 ? 12 : next - 1) : next;
                m = skip(w, "to") ? 60 - off : off;
                const char *end = next_word(w);
                later |= strstr(end, "pm") != NULL || strstr(end, "p.m") != NULL || strstr(end, "evening") != NULL || strstr(end, "afternoon") != NULL;
                early |= strstr(end, "am") != NULL || strstr(end, "a.m") != NULL || strstr(end, "morning") != NULL;
                break;
            }
        }
        if (h >= 0)
            continue;
        if ((sscanf(w, "%2d:%2d", &a, &b) == 2 || sscanf(w, "%2d.%2d", &a, &b) == 2) && a < 24 && b < 60) {
            h = a;
            m = b;
        } else if (v >= 0 && v < 24) {
            b = digits(next_word(w));
            if (b >= 10 && b < 60) {
                h = v;
                m = b;
            } else if (was < 0 && !skip(next_word(w), "minutes") && !skip(next_word(w), "past") && !skip(next_word(w), "to")) {
                h = v;
            }
        } else if (isdigit((unsigned char)*w) && (*p == 'a' || *p == 'p') && p[1] && atoi(w) < 24) {
            h = atoi(w);
        }
    }
    if (h < 0)
        return 0;
    *hour = later && h < 12 ? h + 12 : early && h == 12 ? 0 : h;
    *minute = m;
    return 1;
}

int words_long(const char *sentence)
{
    char text[MAX];
    int number = 0, unit = 0;
    long sum = 0;
    words_numbers(sentence, text, sizeof text);
    for (const char *w = text; *w; w = next_word(w)) {
        if (skip(w, "half an hour") || skip(w, "half hour"))
            return 1800;
        if (skip(w, "quarter of an hour"))
            return 900;
        if (unit && skip(w, "and a half")) {
            sum += unit / 2;
            continue;
        }
        if (isdigit((unsigned char)*w))
            number = atoi(w);
        else if (skip(w, "a") || skip(w, "an"))
            number = 1;
        const char *p = w + strspn(w, "0123456789");
        int is = !strncmp(p, "sec", 3) ? 1 : !strncmp(p, "min", 3) ? 60 : !strncmp(p, "hour", 4) ? 3600 : 0;
        if (is && number > 0 && number < 100000) {
            sum += (long)number * is;
            unit = is;
            number = 0;
        }
    }
    return sum > 0 && sum < 360000 ? (int)sum : 0;
}

int words_question(const char *s)
{
    static const char *const asks[] = { "who", "who's", "what", "what's", "when", "where", "where's", "why", "how", "which", "is", "are", "does", "did" };
    return skip_any(s, asks, COUNT(asks)) != NULL;
}

const char *words_intent(const char *s)
{
    static const char *const starts[] = { "set", "wake me", "make", "create", "start", "put", "add", "new", "please", "can you", "could you", "i want" };
    int hour, minute;
    if (!skip_any(s, starts, COUNT(starts)))
        return NULL;
    for (const char *w = s; *w; w = next_word(w)) {
        if ((skip(w, "alarm") || skip(w, "wake me")) && words_time(s, &hour, &minute))
            return "alarm";
        if (skip(w, "timer") && words_long(s))
            return "timer";
        if ((skip(w, "folder") || skip(w, "directory")) && (strstr(w, " called ") || strstr(w, " named ")))
            return "mkdir";
    }
    return NULL;
}
