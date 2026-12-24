/* The calls that picoos gives to an app (core.h). */
#include <string.h>

#include "core.h"
#include "os.h"

static const struct core core = {
    CORE_CALLS, plat_write, plat_read_key, plat_key_ready, plat_millis, plat_sleep, plat_wifi_state, plat_bt_now,
    plat_tcp_open, plat_tcp_send, plat_tcp_recv, plat_tcp_close, plat_ram_free
};

int core_run(const struct guest *app, const char *words)
{
    if (app->data != app->data_end)
        memcpy(app->data, app->data_from, (size_t)(app->data_end - app->data));
    if (app->bss != app->bss_end)
        memset(app->bss, 0, (size_t)(app->bss_end - app->bss));
    term_flush();
    app->run(&core, words);
    plat_tcp_close();
    return PLAT_OK;
}
