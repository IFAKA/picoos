/* A plain sentence -> the command lines that do it. The action comes from nl.h; the names, times and words from here. */
#ifndef PICOOS_WORDS_H
#define PICOOS_WORDS_H
#include <stddef.h>

enum { PLAN_MOST = 4, PLAN_LINE = 240, WORDS_KEEP = 96 };

/* What a sentence may lean on. The caller fills it; words_plan moves the last ones on as it goes. */
struct words_about {
    const char *names;       /* what is in this directory: "ffile\0ddirectory\0\0" */
    long long now;           /* seconds since 1970 on the wall's clock; small: not set */
    int timer, alarm;        /* the number of the only timer and the only alarm, 0: none or several */
    int brightness;
    char file[WORDS_KEEP];   /* "it": the last file or directory */
    char place[WORDS_KEEP];  /* "there": the last directory */
    char source[WORDS_KEEP]; /* "the original", after a copy */
    char text[WORDS_KEEP];   /* the last note */
    char media[WORDS_KEEP];  /* the last yt, music or pins line */
    char line[WORDS_KEEP];   /* the last line of all */
};

struct plan {
    int n;
    struct step {
        char line[PLAN_LINE];
        const char *missing; /* the question for a detail that was not said, or NULL */
        int ask;             /* it deletes, moves or forgets: only after a y */
        int sure;            /* percent */
    } step[PLAN_MOST];
};
void words_plan(const char *sentence, struct words_about *about, struct plan *plan); /* n = 0: not an order */
void words_remember(struct words_about *about, const char *line); /* a line that was typed as a command */
size_t words_ram(void);
#endif
