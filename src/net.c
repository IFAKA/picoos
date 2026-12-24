/* wifi and ping. The saved network is rejoined at boot and whenever it is
 * lost, without ever waiting for it. */
#include <stdio.h>
#include <string.h>

#include "os.h"

#define JOIN_MS 30000u  /* one join may take this long */
#define RETRY_MS 15000u /* between background attempts */
#define SHOW_MS 3000u   /* the corner stays this long once all is connected */
#define CTRL(c) ((c) & 31)

typedef struct {
    char ssid[33];
    char pass[65];
} wifi_record;

static struct {
    wifi_record saved, typed; /* saved.ssid "" = none */
    unsigned tried;           /* when the last join was started */
    char corner[16];          /* what the corner says, or said before it hid */
    unsigned shown;           /* when it began to say that */
    int hidden;
} net;

size_t net_ram(void)
{
    return sizeof net;
}

static const char *state_text(int state)
{
    switch (state) {
    case PLAT_WIFI_UP: return "connected";
    case PLAT_WIFI_JOINING: return "connecting";
    case PLAT_WIFI_NONET: return "network not found";
    case PLAT_WIFI_BADAUTH: return "wrong password";
    case PLAT_WIFI_FAILED: return "failed to connect";
    default: return "not connected";
    }
}

static int start(const wifi_record *w)
{
    net.tried = plat_millis();
    return plat_wifi_join(w->ssid, w->pass);
}

void net_boot(void)
{
    if (plat_net_load(&net.saved, sizeof net.saved) != PLAT_OK) {
        memset(&net.saved, 0, sizeof net.saved);
        return;
    }
    net.saved.ssid[sizeof net.saved.ssid - 1] = '\0';
    net.saved.pass[sizeof net.saved.pass - 1] = '\0';
    start(&net.saved);
}

/* The corner: `wifi` connected, `wifi..` on its way, `wifi!` failed; the same for `bt`. Only what is set up is named. */
static void corner(void)
{
    char text[sizeof net.corner];
    int wifi = net.saved.ssid[0] ? plat_wifi_state() : PLAT_ENODEV, bt = plat_bt_now();
    const char *w = "", *b = "";
    if (wifi >= 0)
        w = wifi == PLAT_WIFI_UP ? " wifi" : wifi == PLAT_WIFI_JOINING ? " wifi.." : " wifi!";
    if (bt > PLAT_BT_NONE)
        b = bt == PLAT_BT_UP ? " bt" : bt == PLAT_BT_FAILED ? " bt!" : " bt..";
    snprintf(text, sizeof text, "%s%s%s", w, b, *w || *b ? " " : "");
    if (strcmp(text, net.corner)) {
        strcpy(net.corner, text);
        net.shown = plat_millis();
        net.hidden = 0;
        plat_status(text);
    } else if (!net.hidden && !strpbrk(text, ".!") && plat_millis() - net.shown >= SHOW_MS) {
        net.hidden = 1;
        plat_status(NULL);
    }
}

void net_tick(void)
{
    corner();
    if (!net.saved.ssid[0])
        return;
    int state = plat_wifi_state();
    unsigned wait = state == PLAT_WIFI_JOINING ? JOIN_MS : RETRY_MS;
    if (state != PLAT_WIFI_UP && plat_millis() - net.tried >= wait)
        start(&net.saved);
}

/* Reads a line without showing it. 0 if cancelled or too long. */
static int read_password(char *out, size_t size)
{
    size_t len = 0;
    int too_long = 0;
    term_puts("password: ");
    for (;;) {
        int k = term_key();
        if (k == KEY_ENTER)
            break;
        if (k == KEY_EOF || k == CTRL('c')) {
            term_puts("^C\n");
            return 0;
        }
        if (k == KEY_BACKSPACE) {
            if (len)
                len--;
        } else if (k >= 32 && k < 256) {
            if (len + 1 < size)
                out[len++] = (char)k;
            else
                too_long = 1;
        }
    }
    out[len] = '\0';
    term_putc('\n');
    if (too_long || (len && len < 8)) {
        term_puts("wifi: a password has 8 to 64 characters (none: just Enter)\n");
        return 0;
    }
    return 1;
}

/* Waits for the join that the user asked for; returns the last state. */
static int join_and_wait(const wifi_record *w)
{
    if (start(w) != PLAT_OK)
        return PLAT_WIFI_FAILED;
    unsigned from = plat_millis();
    int result = PLAT_WIFI_JOINING;
    while (plat_millis() - from < JOIN_MS) {
        plat_sleep(100);
        int state = plat_wifi_state();
        if (state == PLAT_WIFI_UP || state == PLAT_WIFI_BADAUTH || state == PLAT_WIFI_FAILED)
            return state;
        if (state == PLAT_WIFI_NONET) { /* one scan can miss it: try again */
            result = state;
            plat_sleep(1000);
            if (start(w) != PLAT_OK)
                return PLAT_WIFI_FAILED;
        }
    }
    return result;
}

static void join(const char *name)
{
    size_t n = strlen(name);
    if (n == 0 || n >= sizeof net.typed.ssid) {
        term_puts("wifi: a network name has 1 to 32 characters\n");
        return;
    }
    memset(&net.typed, 0, sizeof net.typed);
    memcpy(net.typed.ssid, name, n);
    if (read_password(net.typed.pass, sizeof net.typed.pass)) {
        term_puts("connecting...\n");
        term_flush();
        int state = join_and_wait(&net.typed);
        if (state == PLAT_WIFI_UP) {
            char ip[16];
            plat_wifi_ip(ip);
            term_puts("connected, ip ");
            term_puts(ip);
            term_putc('\n');
            net.saved = net.typed;
            if (plat_net_save(&net.saved, sizeof net.saved) != PLAT_OK)
                term_puts("wifi: could not save, it will be forgotten at power off\n");
        } else {
            plat_wifi_leave();
            net.tried = plat_millis() - RETRY_MS; /* back to the saved one now */
            term_puts("wifi: ");
            term_puts(state == PLAT_WIFI_JOINING ? "no answer in 30 s" : state_text(state));
            term_puts(", not saved\n");
        }
    }
    memset(&net.typed, 0, sizeof net.typed);
}

static void show(int state)
{
    if (!net.saved.ssid[0]) {
        term_puts("wifi: no saved network (wifi NAME)\n");
        return;
    }
    term_text(net.saved.ssid);
    term_puts(": ");
    term_puts(state_text(state));
    if (state == PLAT_WIFI_UP) {
        char ip[16];
        plat_wifi_ip(ip);
        term_puts(", ip ");
        term_puts(ip);
    }
    term_putc('\n');
}

void net_wifi(int argc, char **argv)
{
    int state = plat_wifi_state();
    if (state == PLAT_ENODEV) {
        term_puts("wifi: needs the Pico\n");
    } else if (argc == 1) {
        show(state);
    } else if (argc != 2) {
        term_puts("wifi: use wifi NAME (quote a name with spaces) or wifi off\n");
    } else if (!strcmp(argv[1], "off")) {
        memset(&net.saved, 0, sizeof net.saved);
        plat_wifi_leave();
        term_puts(plat_net_save(NULL, 0) == PLAT_OK ? "wifi: network forgotten\n"
                                                    : "wifi: could not erase the saved network\n");
    } else {
        join(argv[1]);
    }
}

void net_ping(int argc, char **argv)
{
    int state = plat_wifi_state();
    if (state == PLAT_ENODEV) {
        term_puts("ping: needs the Pico\n");
        return;
    }
    if (argc != 2) {
        term_puts("ping: needs one HOST\n");
        return;
    }
    if (state != PLAT_WIFI_UP) {
        term_puts("ping: not connected (see wifi)\n");
        return;
    }
    term_flush();
    char ip[16] = "", text[48];
    int ms = plat_ping(argv[1], ip);
    term_text(argv[1]);
    if (ms >= 0)
        snprintf(text, sizeof text, " (%s): answer in %d ms\n", ip, ms);
    else if (ms == PLAT_ENOENT)
        snprintf(text, sizeof text, ": unknown host\n");
    else if (ms == PLAT_ETIMEDOUT)
        snprintf(text, sizeof text, " (%s): no answer in 5 s\n", ip);
    else
        snprintf(text, sizeof text, ": network error\n");
    term_puts(text);
}

#define BT_PAIR_MS 90000u
#define BT_JOIN_MS 15000u

/* Waits for the keyboard and says each step; Esc, q or ^C gives up. */
static void bt_wait(unsigned max_ms)
{
    char name[32], text[120];
    unsigned long code;
    unsigned from = plat_millis();
    for (int last = -1;;) {
        int state = plat_bt_state(name, sizeof name, &code);
        if (state != last) {
            if (state == PLAT_BT_LOOKING)
                term_puts("bt: turn Bluetooth off on the computer the keyboard uses,\nthen hold its pairing key until the light blinks (Esc stops)\n");
            else if (state == PLAT_BT_JOINING)
                snprintf(text, sizeof text, last == PLAT_BT_LOOKING ? "bt: found %s, connecting\n" : "bt: connecting to %s: press a key on it\n", name), term_puts(text);
            else if (state == PLAT_BT_CODE)
                snprintf(text, sizeof text, code ? "bt: type %06lu on the keyboard, then Enter\n" : "bt: type 0000 on the keyboard, then Enter\n", code), term_puts(text);
            last = state;
        }
        if (state == PLAT_BT_UP) {
            snprintf(text, sizeof text, "bt: %s connected\n", name);
            term_puts(text);
            return;
        }
        if (state == PLAT_BT_FAILED || state < 0) {
            plat_bt_stop();
            term_puts("bt: could not connect (bt tries again, bt pair starts over)\n");
            return;
        }
        if (plat_millis() - from >= max_ms) {
            plat_bt_stop();
            term_puts("bt: no answer from the keyboard\n");
            return;
        }
        if (plat_key_ready(100)) {
            int c = plat_read_key();
            if (c == 27 || c == 'q' || c == 3 || c == KEY_EOF) {
                plat_bt_stop();
                term_puts("bt: stopped\n");
                return;
            }
        }
    }
}

void net_bt(int argc, char **argv)
{
    char name[32];
    unsigned long code;
    int state = plat_bt_state(name, sizeof name, &code);
    int pair = argc == 2 && !strcmp(argv[1], "pair");
    if (state == PLAT_ENODEV) {
        term_puts("bt: needs the Pico\n");
    } else if (state < 0) {
        term_puts("bt: the radio did not start\n");
    } else if (argc == 2 && !strcmp(argv[1], "off")) {
        term_puts(plat_bt_forget() == PLAT_OK ? "bt: keyboard forgotten\n" : "bt: the radio did not start\n");
    } else if (argc > 1 && !pair) {
        term_puts("bt: use bt, bt pair (another keyboard) or bt off\n");
    } else {
        pair |= state == PLAT_BT_NONE;
        if ((pair || state != PLAT_BT_UP) && plat_bt_start(pair) != PLAT_OK)
            term_puts("bt: the radio did not start\n");
        else
            bt_wait(pair ? BT_PAIR_MS : BT_JOIN_MS);
    }
}
