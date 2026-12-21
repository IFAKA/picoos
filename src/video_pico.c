/* `yt`: the Mac sends JPEG pictures to TCP port 5000, this shows them.
 * Record: u32 length, u32 time in ms (both little endian), JPEG bytes.
 * Time 0 starts a video. Reply per picture: 6 shown, 21 too late;
 * R: the first picture comes in LEAD_MS.
 * Pictures wait in a ring buffer and are shown at their time, so a short network
 * stall is not seen. A 160x120 picture is shown doubled.
 * Core 0: network, keys. Core 1 (only while a video runs): decode, draw. */
#include <string.h>

#include "hardware/sync.h"
#include "lwip/tcp.h"
#include "pico/cyw43_arch.h"
#include "pico/multicore.h"
#include "pico/stdio.h"
#include "pico/stdlib.h"
#include "pico/util/queue.h"

#define __LINUX__ /* the decoder: plain C, not Arduino */
#include "jpeg.inl"

#include "console.h"
#include "lcd.h"
#include "os.h"
#include "pico_lcd.h"

#define RING (240u * 1024) /* yt.py keeps less than this unanswered */
#define MAX_FRAME (32u * 1024)
#define PREFILL_MS 4000 /* stored before the first picture is shown */
#define LATE_MS 100
#define LEAD_MS 1000 /* from "starting" to the first picture, so the sound can be set up */

/* head and tail only grow; a place in the ring is them % RING.
 * A record never wraps: a length of 0 in the ring means "go on at the start". */
static uint8_t ring[RING] __attribute__((aligned(4)));
static volatile uint32_t head, tail; /* written by core 0, read by core 1 */
static volatile uint32_t newest;     /* time of the last record stored */
static volatile bool quit, done;
static plat_video_stats stats; /* core 1 writes, core 0 reads after `done` */
static uint64_t busy_us;
static queue_t replies;

/* ---- core 1 ---- */

static JPEGIMAGE jpeg;
static int ox, oy, vw, vh, scale;
static uint16_t strip[8192] __attribute__((aligned(4))); /* one decoded block, doubled */
static uint32_t core1_stack[2048];

static void send(int x, int y, int w, int h, const uint16_t *px)
{
    uint8_t c[4] = { x >> 8, x, (x + w - 1) >> 8, x + w - 1 };
    uint8_t r[4] = { y >> 8, y, (y + h - 1) >> 8, y + h - 1 };
    lcd_io_cmd(0x2A, c, 4);
    lcd_io_cmd(0x2B, r, 4);
    lcd_io_cmd(0x2C, NULL, 0);
    pico_lcd_start((const uint8_t *)px, (size_t)w * (size_t)h * 2);
}

static void black(void)
{
    pico_lcd_wait();
    memset(strip, 0, sizeof strip);
    for (int y = 0; y < LCD_H; y += 8) {
        send(0, y, LCD_W, 8, strip);
        pico_lcd_wait();
    }
}

/* copy (and double) the decoded block, then send it while the next one is decoded */
static int draw(JPEGDRAW *d)
{
    int w = d->iWidthUsed > 0 ? d->iWidthUsed : d->iWidth;
    int h = d->iHeight;
    if (d->x + w > vw)
        w = vw - d->x;
    if (d->y + h > vh)
        h = vh - d->y;
    if (w <= 0 || h <= 0)
        return 1;
    int room = (int)(sizeof strip / 2) / (w * scale * scale);
    if (h > room)
        h = room;
    pico_lcd_wait();
    for (int y = 0; y < h; y++) {
        const uint16_t *from = d->pPixels + y * d->iWidth;
        uint16_t *to = strip + y * scale * w * scale;
        if (scale == 1) {
            memcpy(to, from, (size_t)w * 2);
            continue;
        }
        uint32_t *two = (uint32_t *)to; /* one store for both copies */
        for (int x = 0; x < w; x++)
            two[x] = from[x] * 0x10001u;
        memcpy(to + 2 * w, to, (size_t)w * 4);
    }
    send(ox + d->x * scale, oy + d->y * scale, w * scale, h * scale, strip);
    return 1;
}

static void show(uint8_t *data, uint32_t size)
{
    if (!JPEG_openRAM(&jpeg, data, (int)size, draw))
        return;
    int w = JPEG_getWidth(&jpeg), h = JPEG_getHeight(&jpeg);
    if (w <= LCD_W && h <= LCD_H) {
        if (w != vw || h != vh) {
            black();
            vw = w, vh = h;
            scale = w * 2 <= LCD_W && h * 2 <= LCD_H ? 2 : 1;
            ox = (LCD_W - w * scale) / 2, oy = (LCD_H - h * scale) / 2;
        }
        JPEG_setPixelType(&jpeg, RGB565_BIG_ENDIAN);
        JPEG_decode(&jpeg, 0, 0, 0);
        pico_lcd_wait();
    }
    JPEG_close(&jpeg);
}

static uint32_t ms(void)
{
    return to_ms_since_boot(get_absolute_time());
}

static void reply(uint8_t r)
{
    while (!queue_try_add(&replies, &r) && !quit)
        sleep_us(200);
}

static void player(void)
{
    uint32_t base = 0;
    while (!quit) {
        if (tail == head) {
            sleep_us(200);
            continue;
        }
        __dmb();
        uint32_t pos = tail % RING, size, t;
        memcpy(&size, ring + pos, 4);
        if (size == 0) {
            tail += RING - pos;
            continue;
        }
        memcpy(&t, ring + pos + 4, 4);
        if (t == 0) { /* a new video: store some of it first */
            uint32_t from = ms();
            while (newest < PREFILL_MS && head - tail < RING / 4 * 3 && ms() - from < 8000 && !quit)
                sleep_ms(2);
            reply('R');
            base = ms() + LEAD_MS;
        }
        while ((int32_t)(base + t - ms()) > 0 && !quit)
            sleep_us(200);
        if (quit)
            break;
        if (t == 0 || (int32_t)(ms() - base - t) <= LATE_MS) {
            uint32_t from = time_us_32();
            show(ring + pos + 8, size);
            busy_us += time_us_32() - from;
            stats.shown++;
            reply(6);
        } else {
            stats.late++;
            reply(21);
        }
        tail += 8 + ((size + 3) & ~3u);
    }
    black();
    done = true;
    for (;;)
        __wfe();
}

/* ---- storing what arrives (core 0, lwIP callbacks) ---- */

static uint32_t wr, have, size; /* have counts the 8 header bytes too */
static uint8_t hdr[8];
static struct tcp_pcb *client;
static bool gone; /* the Mac was here and left */

static void feed(const uint8_t *p, uint32_t len)
{
    while (len) {
        if (have < 8) {
            hdr[have++] = *p++;
            len--;
            if (have < 8)
                continue;
            memcpy(&size, hdr, 4);
            if (size == 0 || size > MAX_FRAME) {
                have = 0;
                continue;
            }
            uint32_t pos = wr % RING, need = 8 + ((size + 3) & ~3u);
            if (pos + need > RING) {
                memset(ring + pos, 0, 4);
                wr += RING - pos;
                pos = 0;
            }
            if (wr + need - tail > RING) { /* the sender ignored the limit */
                have = 0;
                return;
            }
            memcpy(ring + pos, hdr, 8);
            continue;
        }
        uint32_t n = size - (have - 8);
        if (n > len)
            n = len;
        memcpy(ring + wr % RING + have, p, n);
        p += n;
        len -= n;
        have += n;
        if (have - 8 == size) {
            memcpy((void *)&newest, hdr + 4, 4);
            wr += 8 + ((size + 3) & ~3u);
            __dmb();
            head = wr;
            have = 0;
        }
    }
}

static void detach(void)
{
    if (client) {
        tcp_recv(client, NULL);
        tcp_err(client, NULL);
        tcp_abort(client);
        client = NULL;
    }
}

static err_t received(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg, (void)err;
    if (!p) {
        detach();
        gone = true;
        return ERR_ABRT;
    }
    for (struct pbuf *q = p; q; q = q->next)
        feed(q->payload, q->len);
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static void broken(void *arg, err_t err)
{
    (void)arg, (void)err;
    client = NULL; /* lwIP already freed it */
    gone = true;
}

static err_t accepted(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !pcb)
        return ERR_VAL;
    if (client) { /* one video at a time */
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    client = pcb;
    tcp_nagle_disable(pcb);
    tcp_recv(pcb, received);
    tcp_err(pcb, broken);
    return ERR_OK;
}

static struct tcp_pcb *open_port(void)
{
    cyw43_arch_lwip_begin();
    struct tcp_pcb *s = tcp_new(), *listening = NULL;
    if (s) {
        ip_set_option(s, SOF_REUSEADDR);
        if (tcp_bind(s, IP_ADDR_ANY, 5000) == ERR_OK)
            listening = tcp_listen(s);
        if (listening)
            tcp_accept(listening, accepted);
        else
            tcp_close(s);
    }
    cyw43_arch_lwip_end();
    return listening;
}

/* for the `picoos` program on the Mac; not for the screen */
static void tell_mac(const char *s)
{
    stdio_put_string(s, (int)strlen(s), false, false);
    stdio_flush();
}

/* ---- the command ---- */

int plat_video(const char *url, plat_video_stats *out)
{
    static bool ready;
    if (!ready) {
        queue_init(&replies, 1, 64);
        ready = true;
    }
    head = tail = newest = wr = have = 0;
    vw = vh = 0;
    quit = done = gone = false;
    busy_us = 0;
    memset(&stats, 0, sizeof stats);
    uint8_t owed[64]; /* replies not yet accepted by the sender's side */
    uint32_t owing = 0;
    while (queue_try_remove(&replies, owed))
        ;

    struct tcp_pcb *port = open_port();
    if (!port)
        return PLAT_EIO;
    multicore_launch_core1_with_stack(player, core1_stack, sizeof core1_stack);
    char ip[16];
    plat_wifi_ip(ip);
    cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM); /* power saving delays every packet */
    tell_mac("\x1b]7777;play;");
    tell_mac(ip);
    tell_mac(";");
    tell_mac(url);
    tell_mac("\x07");

    for (;;) {
        cyw43_arch_lwip_begin();
        while (owing < sizeof owed && queue_try_remove(&replies, &owed[owing]))
            owing++;
        /* tcp_write can be out of memory for a moment: keep the replies and retry */
        if (owing && client && tcp_write(client, owed, (u16_t)owing, TCP_WRITE_FLAG_COPY) == ERR_OK) {
            owing = 0;
            tcp_output(client);
        }
        bool left = gone;
        cyw43_arch_lwip_end();
        int key = getchar_timeout_us(200);
        if (left || key == 'q' || key == 3)
            break;
    }

    tell_mac("\x1b]7777;stop\x07");
    quit = true;
    while (!done)
        sleep_ms(1);
    multicore_reset_core1();
    cyw43_arch_lwip_begin();
    detach();
    tcp_close(port);
    cyw43_arch_lwip_end();
    cyw43_wifi_pm(&cyw43_state, CYW43_DEFAULT_PM);
    console_redraw();
    *out = stats;
    out->ms_each = stats.shown ? (unsigned)(busy_us / 1000 / stats.shown) : 0;
    return PLAT_OK;
}
