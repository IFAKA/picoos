/* `talk`: one spoken sentence, through the headphones' microphone, becomes the name of an action (the nl repo's voice.c). */
#ifndef PICOOS_TALK_H
#define PICOOS_TALK_H
#include <stddef.h>
int talk_listen(char *action, size_t n); /* 1: `action` is one of nl's names; 0: nothing to do, and it said why */
#endif
