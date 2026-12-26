/* The calls that picoos gives to an app (core.h). */
#include <string.h>

#include "console.h"
#include "core.h"
#include "lcd.h"
#include "os.h"
#include "sound.h"

static const struct core core = {
    CORE_CALLS, plat_write, plat_read_key, plat_key_ready, plat_millis, plat_sleep, plat_wifi_state, plat_bt_now,
    plat_tcp_open, plat_tcp_send, plat_tcp_recv, plat_tcp_close, plat_ram_free,
    console_hold, lcd_blit, link_open, link_send, link_recv, link_close, plat_browse_video,
    fs_slurp, fs_save,
    sound_start, sound_state, sound_name, sound_play, sound_drop, sound_played, sound_poll, sound_volume,
    sound_room, sound_write
};

int core_run(const struct guest *app, const char *words)
{
    if (app->data != app->data_end)
        memcpy(app->data, app->data_from, (size_t)(app->data_end - app->data));
    if (app->bss != app->bss_end)
        memset(app->bss, 0, (size_t)(app->bss_end - app->bss));
    term_flush();
    app->run(&core, words);
    link_close();
    sound_rest(); /* the headphones stay connected for the next app */
    console_hold(0);
    return PLAT_OK;
}
