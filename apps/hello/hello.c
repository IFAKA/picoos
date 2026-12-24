/* The smallest app that runs inside picoos: keyboard and Wi-Fi stay on. Copy this file to make an app. */
#include <string.h>

#include "core.h"
#include "plat.h"

static const struct core *os;
static char page[512];
static int keys = 0; /* in .bss: 0 on every start */
static char mark[] = "> "; /* in .data */

static void say(const char *s) { os->write(s, strlen(s)); }

static void number(unsigned long n)
{
    char text[12], *p = text + sizeof text - 1;
    *p = 0;
    do
        *--p = (char)('0' + n % 10);
    while (n /= 10);
    say(p);
}

/* Asks a public site for its first page and shows the first line of the answer. */
static void fetch(void)
{
    static const char ask[] = "HEAD / HTTP/1.0\r\nHost: example.com\r\n\r\n";
    unsigned from = os->millis();
    long n = -1;
    if (os->tcp_open("example.com", 80) == PLAT_OK) {
        if (os->tcp_send(ask, sizeof ask - 1) == PLAT_OK)
            n = os->tcp_recv(page, sizeof page - 1, 5000);
        os->tcp_close();
    }
    if (n <= 0) {
        say("\r\nno answer from the web\r\n");
        return;
    }
    page[n] = 0;
    page[strcspn(page, "\r\n")] = 0;
    say("\r\nexample.com: ");
    say(page);
    say(", ");
    number(os->millis() - from);
    say(" ms\r\n");
}

static void state(void)
{
    say("\r\nWi-Fi ");
    say(os->wifi_state() == PLAT_WIFI_UP ? "on" : "off");
    say(", keyboard ");
    say(os->bt_now() == PLAT_BT_UP ? "on" : "off");
    say(", up ");
    number(os->millis() / 1000);
    say(" s, keys ");
    number((unsigned long)keys);
    say(", free RAM ");
    number(os->ram_free());
    say("\r\n");
}

static int run(const struct core *core, const char *words)
{
    os = core;
    say("hello app. You typed: ");
    say(words);
    say("\r\nTab: state  Enter: ask the web  q: back");
    state();
    say(mark);
    for (;;) {
        int k = os->read_key();
        if (k == 'q' || k == KEY_EOF)
            break;
        keys++;
        if (k == KEY_ENTER || k == '\t') {
            if (k == KEY_ENTER)
                fetch();
            else
                state();
            say(mark);
        } else if (k >= ' ' && k < 127) {
            char c = (char)k;
            os->write(&c, 1);
        }
    }
    say("\r\n");
    return 0;
}

APP("hello", "example app", run);
