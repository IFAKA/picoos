/* `talk`: one spoken sentence, through the headphones' microphone, becomes words (Groq's Whisper, over Wi-Fi). */
#ifndef PICOOS_TALK_H
#define PICOOS_TALK_H
#include <stddef.h>
int talk_listen(char *words, size_t n); /* 1: what was said; 0: nothing, and it told why */
void talk_key(void);                    /* asks for the key and saves it */
#endif
