/* A Bluetooth keyboard's reports -> the bytes a terminal sends (keys.c reads those). US layout. */
#ifndef HIDKEYS_H
#define HIDKEYS_H
#include <stdint.h>

#define HIDKEYS_MAX 6
/* mods: the 8 modifier bits (0xE0 first); keys: usages now down, 0 = none. Calls must not interrupt each other. */
void hidkeys_report(uint8_t mods, const uint8_t keys[HIDKEYS_MAX], unsigned now_ms);
void hidkeys_release(void);          /* the keyboard is gone: nothing is down */
int hidkeys_get(unsigned now_ms);    /* next byte or -1; repeats a held key (the keyboard does not) */
#endif
