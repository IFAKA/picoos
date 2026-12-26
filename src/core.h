/* An app that runs while picoos stays: the radio, the keyboard and the screen keep working, because picoos does them.
 * It is linked at GUEST_AT (the browser: at BROWSER_AT, layout.h) and runs from flash; its data sits at GUEST_RAM. It has no SDK and no driver: everything
 * goes through struct core. picoos calls run(); returning goes back to the prompt.
 * It shares picoos's 4 KB stack, so large arrays are static. A crash in it takes picoos down too. */
#ifndef PICOOS_CORE_H
#define PICOOS_CORE_H

#include <stddef.h>
#include <stdint.h>
#include "link.h"

#define APP_MAGIC "PICOAPP1"
struct app_label {
    char magic[12]; /* APP_MAGIC */
    char names[24]; /* the words that start it, one space between */
    char help[28];
};

#define GUEST_AT 0xFA000u        /* flash: 24 KB between the Wi-Fi firmware and the files (apps/app.ld has the same numbers) */
#define GUEST_SIZE 0x6000u
#define GUEST_RAM 0x20040000u    /* 256 KB, up to the end of the main RAM */
#define GUEST_RAM_END 0x20080000u
#define GUEST_RAM_LOW 0x20028000u /* an app may start this low (`play`): picoos's heap must still be under it */
#define CORE_CALLS 6             /* goes up by one when calls are added at the end; none is ever moved or taken out */

/* The same meaning as plat_NAME in plat.h, where keys and states are listed. */
struct core {
    uint32_t calls; /* CORE_CALLS of this picoos */
    void (*write)(const char *s, size_t n);
    int (*read_key)(void);
    int (*key_ready)(int ms);
    unsigned (*millis)(void);
    void (*sleep)(unsigned ms);
    int (*wifi_state)(void);
    int (*bt_now)(void);
    int (*tcp_open)(const char *host, int port);
    int (*tcp_send)(const void *p, size_t n);
    long (*tcp_recv)(void *p, size_t n, int ms);
    void (*tcp_close)(void);
    size_t (*ram_free)(void); /* bytes that picoos does not use, the app's own included */
    /* since 2 */
    void (*screen)(int on); /* 1: the app draws the whole screen itself, until 0 or its end */
    void (*blit)(int x, int y, int w, int h, const uint8_t *px); /* 320x240, RGB565, high byte first */
    int (*link_open)(const char *host, int port, int secure, const struct root *roots, int n); /* link.h */
    int (*link_send)(const void *p, size_t n);
    long (*link_recv)(void *p, size_t n, int ms);
    void (*link_close)(void);
    int (*browse_video)(const char *url, const char *page, unsigned long skip, long y); /* returns only on failure */
    /* since 3 */
    long (*load)(const char *path, char *p, size_t n); /* a whole file: bytes read (cut at n), or PLAT_E... */
    int (*save)(const char *path, const void *p, size_t n);
    /* since 4: headphones (sound.h, the same meanings). The Mac has none: sound_state() is SOUND_NONE. */
    void (*sound_start)(void *mem, int size);
    int (*sound_state)(void);
    const char *(*sound_name)(void);
    void (*sound_play)(int on);
    void (*sound_drop)(void);
    uint32_t (*sound_played)(void);
    void (*sound_poll)(void);
    void (*sound_volume)(int percent);
    int (*sound_room)(void);
    void (*sound_write)(const int16_t *lr, int n);
    /* since 5 */
    void *(*lend)(size_t *n); /* memory of commands that cannot run beside the app (words, scripts, find, ssh); zeroed again at its end */
    /* The second core. fn must not return; it may stand still in __wfe. picoos stops it when the app ends, and holds it while flash is written. */
    int (*core1_start)(void (*fn)(void), uint32_t *stack, size_t bytes);
    void (*core1_stop)(void);
    int (*read_byte)(int timeout_ms); /* what was typed or what the computer sent, byte by byte; -1: nothing */
    void (*speed)(int fast);          /* 150 MHz in place of 125 while a video plays; picoos puts it back */
    /* pixels in the background: a window of the screen, then its pixels in pieces. pixels() waits for the piece before,
       px stays untouched until the next call returns. pixels(NULL, 0) ends it, before any other drawing. */
    void (*window)(int x, int y, int w, int h);
    void (*pixels)(const uint8_t *px, size_t n);
    /* since 6 */
    int (*sound_aac)(const uint8_t *au, int n); /* sound.h */
};

struct guest {
    struct app_label label;
    uint32_t calls; /* the CORE_CALLS it needs */
    const uint8_t *data_from;
    uint8_t *data, *data_end, *bss, *bss_end;
    int (*run)(const struct core *core, const char *words);
};

#ifdef __arm__
extern uint8_t app_data_from[], app_data[], app_data_end[], app_bss[], app_bss_end[];
#define APP_MEMORY app_data_from, app_data, app_data_end, app_bss, app_bss_end
#else /* the Mac loads it by itself */
#define APP_MEMORY NULL, NULL, NULL, NULL, NULL
#endif

/* Once in the app's code. */
#define APP(names, help, run) \
    extern const struct guest app_head; \
    const struct guest app_head __attribute__((used, section(APP_SECTION))) = \
        { { APP_MAGIC, names, help }, CORE_CALLS, APP_MEMORY, run }
#ifdef __arm__
#define APP_SECTION ".head"
#else
#define APP_SECTION "__DATA,__head"
#endif

int core_run(const struct guest *app, const char *words); /* core.c */
#endif
