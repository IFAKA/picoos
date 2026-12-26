/* What a plain sentence says beyond its action (nl.h): what to play or look for, a time, how long, numbers. */
#ifndef PICOOS_WORDS_H
#define PICOOS_WORDS_H
#include <stddef.h>
void words_tidy(char *s);                                   /* as heard -> as typed: small letters, no . , ! ? at the end of a word */
int words_media(const char *s, char *line, size_t n);       /* 1: line is a yt, music or pins command */
void words_numbers(const char *s, char *out, size_t n);     /* "twenty five times two" -> "25 times 2" */
int words_time(const char *s, int *hour, int *minute);      /* "half past six", "7 pm": 1 */
int words_long(const char *s);                              /* "an hour and a half": seconds, or 0 */
int words_question(const char *s);                          /* it starts like one */
const char *words_intent(const char *s);                     /* an action so plain that nl is not asked, or NULL */
#endif
