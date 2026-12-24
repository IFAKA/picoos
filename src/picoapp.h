/* The rule for an app, for a program of its own (the player); an app inside picoos follows core.h.
 * An app is a program linked at the start of a flash slot, with one label. picoos starts it when one of its names is
 * typed, with the typed words at ARGS_AT. It goes back to picoos by setting watchdog scratch 0 to 0 and restarting. */
#ifndef PICOOS_APP_H
#define PICOOS_APP_H

#include <stddef.h>
#include <string.h>

#define APP_SLOTS 2       /* 0: 0x310000, 544 KB (the player). 1: 0x398000, 412 KB (the browser, an app inside picoos) */
#define ARGS_AT 0x30E000u /* "ARG1", then the typed words, 0-ended (written by picoos) */
#define APP_MAGIC "PICOAPP1"

struct app_label {
    char magic[12]; /* APP_MAGIC */
    char names[24]; /* the words that start it, one space between */
    char help[28];
};

/* Once in the app's code. Link with -Wl,--undefined=app_label, or the linker drops it. */
#define APP_LABEL(names, help) \
    extern const struct app_label app_label; \
    const struct app_label app_label __attribute__((used, aligned(4))) = { APP_MAGIC, names, help }

/* The label in the len bytes of a slot, or NULL. */
static inline const struct app_label *app_label_in(const void *slot, size_t len)
{
    const char *p = slot;
    for (size_t i = 0; i + sizeof(struct app_label) <= len; i += 4) {
        const struct app_label *l = (const void *)(p + i);
        if (l->magic[0] == 'P' && !memcmp(l->magic, APP_MAGIC, sizeof APP_MAGIC) &&
            !l->names[sizeof l->names - 1] && !l->help[sizeof l->help - 1])
            return l;
    }
    return NULL;
}

#endif
