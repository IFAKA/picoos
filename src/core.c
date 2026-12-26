/* The calls that picoos gives to an app (core.h). */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "console.h"
#include "core.h"
#include "lcd.h"
#include "os.h"
#include "sound.h"
#include "ytlink.h"

static int borrowed;

/* A video link in the browser, with the video inside picoos: both cannot be in RAM at once, so the browser is left, the
 * video runs, and the browser opens the same page again. */
static jmp_buf out;
static char video[128], resume[1024];
static int browse_video(const char *url, const char *page, unsigned long skip, long y)
{
    struct app_label l;
    if (!plat_app(APP_PLAY, &l))
        return PLAT_ENOENT;
    if (!ytlink(url, video, sizeof video))
        return PLAT_EINVAL;
    if ((size_t)snprintf(resume, sizeof resume, "\x02%lu %ld %s", skip, y, page) >= sizeof resume)
        return PLAT_EIO;
    longjmp(out, 1);
}
static void *lend(size_t *n)
{
    *n = 0;
    if (lang_running())
        return NULL;
    borrowed = 1;
    return plat_lend(n);
}

static const struct core core = {
    CORE_CALLS, plat_write, plat_read_key, plat_key_ready, plat_millis, plat_sleep, plat_wifi_state, plat_bt_now,
    plat_tcp_open, plat_tcp_send, plat_tcp_recv, plat_tcp_close, plat_ram_free,
    console_hold, lcd_blit, link_open, link_send, link_recv, link_close, browse_video,
    fs_slurp, fs_save,
    sound_start, sound_state, sound_name, sound_play, sound_drop, sound_played, sound_poll, sound_volume,
    sound_room, sound_write,
    lend, plat_core1_start, plat_core1_stop, plat_read_byte, plat_speed, lcd_window, plat_pixels,
    sound_aac
};

static int run_once(const struct guest *app, const char *words)
{
    uintptr_t from = (uintptr_t)app->data; /* NULL on the Mac, which has no such limit */
    int low = from && from < GUEST_RAM;
    if (low && !plat_app_memory(from)) {
        term_puts("not enough memory left: restart the Pico, then try again\n");
        return PLAT_OK;
    }
    if (app->data != app->data_end)
        memcpy(app->data, app->data_from, (size_t)(app->data_end - app->data));
    if (app->bss != app->bss_end)
        memset(app->bss, 0, (size_t)(app->bss_end - app->bss));
    term_flush();
    int left = setjmp(out);
    if (!left)
        app->run(&core, words);
    plat_core1_stop();
    link_close();
    sound_stop();
    plat_speed(0);
    size_t lent;
    void *p = borrowed ? plat_lend(&lent) : NULL;
    borrowed = 0;
    if (p)
        memset(p, 0, lent); /* as at boot: its owners expect zeroes */
    if (low)
        plat_app_memory(GUEST_RAM);
    console_hold(0);
    return left ? 1 : PLAT_OK;
}

int core_run(const struct guest *app, const char *words)
{
    int r;
    while ((r = run_once(app, words)) == 1) {
        plat_app_run(APP_PLAY, video);
        words = resume;
    }
    return r;
}
