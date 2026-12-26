/* The Pico 2 W: ILI9341 on SPI0, keys and a copy of the output over USB
 * serial, files in on-board flash. `yt` restarts into the video player (video/). */
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/pwm.h"
#include "hardware/spi.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/nvic.h"
#include "hardware/structs/scb.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "tusb.h"
#include "lwip/dns.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/raw.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "pico/rand.h"
#include "pico/aon_timer.h"
#include "pico/cyw43_arch.h"
#include "wifi_fast.h"
#include "pico/flash.h"
#include "pico/stdio.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"

#include "bt_pico.h"
#include "pico/multicore.h"
#include "sound.h"
#include "console.h"
#include "flashfs.h"
#include "keys.h"
#include "lcd.h"
#include "os.h"
#include "pico_lcd.h"
#include "layout.h"
#include "core.h"
#include "ytlink.h"

/* wiring, as in console-core/pico/pins.h */
#define PIN_CS 17
#define PIN_SCK 18
#define PIN_MOSI 19
#define PIN_DC 20
#define PIN_RST 21
#define PIN_BL 22

/* 1 MB to 3 MB of the 4 MB flash. The program is below (make pico checks it).
 * The last MB stays free: the UF2's RP2350-E10 block is aimed at the flash end. */
#define FS_OFFSET 0x100000u

/* ---- screen wire ---- */

static int dma;

static void output(int pin, int value)
{
    gpio_init((uint)pin);
    gpio_put((uint)pin, value);
    gpio_set_dir((uint)pin, GPIO_OUT);
}

void lcd_io_sleep(int ms)
{
    sleep_ms((uint32_t)ms);
}

void lcd_io_reset(void)
{
    gpio_put(PIN_RST, 1);
    sleep_ms(10);
    gpio_put(PIN_RST, 0);
    sleep_ms(20);
    gpio_put(PIN_RST, 1);
    sleep_ms(150);
}

void lcd_io_cmd(uint8_t cmd, const uint8_t *data, size_t n)
{
    gpio_put(PIN_CS, 0);
    gpio_put(PIN_DC, 0);
    spi_write_blocking(spi0, &cmd, 1); /* returns after the last bit */
    gpio_put(PIN_DC, 1);
    if (n)
        spi_write_blocking(spi0, data, n);
    gpio_put(PIN_CS, 1);
}

void pico_lcd_start(const uint8_t *px, size_t n)
{
    gpio_put(PIN_CS, 0);
    dma_channel_transfer_from_buffer_now((uint)dma, px, (uint32_t)n);
}

void pico_lcd_wait(void)
{
    dma_channel_wait_for_finish_blocking((uint)dma);
    while (spi_is_busy(spi0))
        ;
    gpio_put(PIN_CS, 1);
}

void plat_pixels(const uint8_t *px, size_t n)
{
    if (!px) {
        pico_lcd_wait();
        return;
    }
    dma_channel_wait_for_finish_blocking((uint)dma);
    pico_lcd_start(px, n);
}

static int fast;
void plat_speed(int on)
{
    if (!on == !fast)
        return;
    fast = on;
    set_sys_clock_khz(on ? 150000 : 125000, true);
    clock_configure(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS, clock_get_hz(clk_sys), clock_get_hz(clk_sys));
    spi_set_baudrate(spi0, on ? 75000000 : 62500000);
}

static void dma_setup(void)
{
    dma = dma_claim_unused_channel(true);
    dma_channel_config cfg = dma_channel_get_default_config((uint)dma);
    channel_config_set_transfer_data_size(&cfg, DMA_SIZE_8);
    channel_config_set_dreq(&cfg, spi_get_dreq(spi0, true));
    dma_channel_configure((uint)dma, &cfg, &spi_get_hw(spi0)->dr, NULL, 0, false);
}

/* ---- flash ---- */

typedef struct {
    uint32_t off;
    const uint8_t *page; /* NULL: erase */
} flash_op;

/* While an app runs core 1, a flash write holds that core: it runs from flash. This takes the SDK's place for every
 * flash_safe_execute, BTstack's too. */
static volatile int core1_on;
static uint32_t flash_irq;
static bool flash_core_init(bool init) { (void)init; return true; }
static int flash_enter(uint32_t ms)
{
    if (core1_on && !multicore_lockout_start_timeout_us(ms * 1000ull))
        return PICO_ERROR_TIMEOUT;
    flash_irq = save_and_disable_interrupts();
    return PICO_OK;
}
static int flash_exit(uint32_t ms)
{
    restore_interrupts(flash_irq);
    return !core1_on || multicore_lockout_end_timeout_us(ms * 1000ull) ? PICO_OK : PICO_ERROR_TIMEOUT;
}
flash_safety_helper_t *get_flash_safety_helper(void)
{
    static flash_safety_helper_t helper = { flash_core_init, flash_enter, flash_exit };
    return &helper;
}

static void run_flash_op(void *arg) /* interrupts are off here */
{
    const flash_op *op = arg;
    if (op->page)
        flash_range_program(op->off, op->page, FFS_PAGE);
    else
        flash_range_erase(op->off, FFS_SECTOR);
}

const uint8_t *flash_base(void)
{
    return (const uint8_t *)(XIP_BASE + FS_OFFSET);
}

int flash_erase(uint32_t off)
{
    flash_op op = { FS_OFFSET + off, NULL };
    return flash_safe_execute(run_flash_op, &op, 1000) != PICO_OK;
}

int flash_program(uint32_t off, const uint8_t *page)
{
    flash_op op = { FS_OFFSET + off, page };
    return flash_safe_execute(run_flash_op, &op, 1000) != PICO_OK;
}

/* The white button pulls the flash's chip select low. To see it, that pin is let go for a moment: the flash cannot be
 * read meanwhile, so this runs from RAM with interrupts off (Wi-Fi and Bluetooth wait those few microseconds; core 1
 * is not used). As pico-examples picoboard/button does it. */
static int __no_inline_not_in_flash_func(button_down)(void)
{
    uint32_t irq = save_and_disable_interrupts();
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    for (volatile int i = 0; i < 100; i++) /* the line settles */
        ;
    int down = !(sio_hw->gpio_hi_in & SIO_GPIO_HI_IN_QSPI_CSN_BITS);
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    restore_interrupts(irq);
    return down;
}

int plat_button(void) { return !core1_on && button_down(); } /* core 1 would lose its program */

/* ---- plat.h ---- */

const unsigned char *plat_flash(uint32_t off)
{
    return (const unsigned char *)(XIP_BASE + off);
}

int plat_flash_erase(uint32_t off)
{
    flash_op op = { off, NULL };
    return flash_safe_execute(run_flash_op, &op, 1000) != PICO_OK;
}

int plat_flash_program(uint32_t off, const uint8_t *page)
{
    flash_op op = { off, page };
    return flash_safe_execute(run_flash_op, &op, 1000) != PICO_OK;
}

uint32_t plat_flash_spare(void)
{
    return FS_OFFSET + (uint32_t)flashfs_spare() * FFS_SLOT;
}

int plat_init(const char *root)
{
    (void)root;
    set_sys_clock_khz(125000, true); /* SPI = clk_peri / 2 = 62.5 MHz, no overclock */
    clock_configure(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS,
                    clock_get_hz(clk_sys), clock_get_hz(clk_sys));
    stdio_usb_init();
    spi_init(spi0, 62500000);
    spi_set_format(spi0, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(PIN_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_MOSI, GPIO_FUNC_SPI);
    output(PIN_CS, 1);
    output(PIN_DC, 1);
    output(PIN_RST, 1);
    output(PIN_BL, 0);
    dma_setup();
    console_init();
    gpio_put(PIN_BL, 1);
    flashfs_mount();
    return PLAT_OK;
}

void plat_shutdown(void)
{
}

/* ---- Wi-Fi: cyw43 and lwIP run from a background interrupt, so lwIP calls
 * here are locked. Flash writes turn interrupts off, which holds them back. */

static int radio; /* the chip is started on first use */

int pico_radio_on(void)
{
    if (radio)
        return 1;
    if (cyw43_arch_init())
        return 0;
    cyw43_arch_enable_sta_mode();
    radio = 1;
    return 1;
}

int plat_wifi_state(void)
{
    if (!radio)
        return PLAT_WIFI_OFF;
    wifi_fast_poll();
    switch (cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA)) {
    case CYW43_LINK_UP: return PLAT_WIFI_UP;
    case CYW43_LINK_JOIN:
    case CYW43_LINK_NOIP: return PLAT_WIFI_JOINING;
    case CYW43_LINK_NONET: return PLAT_WIFI_NONET;
    case CYW43_LINK_BADAUTH: return PLAT_WIFI_BADAUTH;
    case CYW43_LINK_FAIL: return PLAT_WIFI_FAILED;
    default: return PLAT_WIFI_OFF;
    }
}

void plat_wifi_leave(void)
{
    if (!radio)
        return;
    cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    sleep_ms(500); /* let the chip report the old link gone */
    cyw43_arch_lwip_begin();
    cyw43_state.wifi_join_state = 0;
    netif_set_link_down(&cyw43_state.netif[CYW43_ITF_STA]);
    cyw43_arch_lwip_end();
}

int plat_wifi_join(const char *ssid, const char *pass)
{
    if (!pico_radio_on())
        return PLAT_EIO;
    int state = plat_wifi_state();
    if (state == PLAT_WIFI_UP || state == PLAT_WIFI_JOINING)
        plat_wifi_leave();
    return wifi_fast_join(ssid, pass) ? PLAT_EIO : PLAT_OK;
}

void plat_wifi_ip(char ip[16])
{
    ip[0] = '\0';
    if (radio)
        ip4addr_ntoa_r(netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_STA]), ip, 16);
}

#define PING_ID 0x5043
#define PING_MS 5000

static struct {
    volatile int resolved, answered; /* resolved: 1 found, -1 no such name */
    ip_addr_t addr;
    uint16_t seq;
    uintptr_t lookup; /* which one dns_found may answer */
} ping;

static void dns_found(const char *name, const ip_addr_t *addr, void *arg)
{
    (void)name;
    if ((uintptr_t)arg != ping.lookup)
        return; /* a late answer to an older ping */
    if (addr)
        ping.addr = *addr;
    ping.resolved = addr ? 1 : -1;
}

static u8_t ping_reply(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *from)
{
    (void)arg;
    (void)pcb;
    struct icmp_echo_hdr echo;
    uint8_t first;
    if (!ip_addr_cmp(from, &ping.addr) || pbuf_copy_partial(p, &first, 1, 0) != 1 ||
        pbuf_copy_partial(p, &echo, sizeof echo, (u16_t)((first & 15) * 4)) != sizeof echo ||
        echo.type != ICMP_ER || echo.id != lwip_htons(PING_ID) || echo.seqno != lwip_htons(ping.seq))
        return 0; /* not ours: lwIP handles it */
    ping.answered = 1;
    pbuf_free(p);
    return 1;
}

static int ping_send(struct raw_pcb *pcb)
{
    struct pbuf *p = pbuf_alloc(PBUF_IP, sizeof(struct icmp_echo_hdr), PBUF_RAM);
    if (!p)
        return 0;
    struct icmp_echo_hdr *echo = p->payload;
    ICMPH_TYPE_SET(echo, ICMP_ECHO);
    ICMPH_CODE_SET(echo, 0);
    echo->chksum = 0;
    echo->id = lwip_htons(PING_ID);
    echo->seqno = lwip_htons(++ping.seq);
    echo->chksum = inet_chksum(echo, sizeof *echo);
    err_t err = raw_sendto(pcb, p, &ping.addr);
    pbuf_free(p);
    return err == ERR_OK;
}

int plat_ping(const char *host, char ip[16])
{
    ip[0] = '\0';
    if (!radio)
        return PLAT_EIO;
    cyw43_arch_lwip_begin();
    ping.resolved = ping.answered = 0;
    err_t err = dns_gethostbyname(host, &ping.addr, dns_found, (void *)++ping.lookup);
    cyw43_arch_lwip_end();
    if (err == ERR_OK) /* an address, or already known */
        ping.resolved = 1;
    else if (err != ERR_INPROGRESS)
        return PLAT_ENOENT;
    for (int i = 0; !ping.resolved && i < PING_MS / 10; i++)
        sleep_ms(10);
    if (ping.resolved != 1)
        return PLAT_ENOENT;
    ipaddr_ntoa_r(&ping.addr, ip, 16);

    cyw43_arch_lwip_begin();
    struct raw_pcb *pcb = raw_new(IP_PROTO_ICMP);
    int sent = 0;
    if (pcb) {
        raw_recv(pcb, ping_reply, NULL);
        raw_bind(pcb, IP_ADDR_ANY);
    }
    absolute_time_t from = get_absolute_time();
    if (pcb)
        sent = ping_send(pcb);
    cyw43_arch_lwip_end();
    int64_t us = 0;
    while (sent && !ping.answered && us < PING_MS * 1000) {
        sleep_us(500);
        us = absolute_time_diff_us(from, get_absolute_time());
    }
    if (pcb) {
        cyw43_arch_lwip_begin();
        raw_remove(pcb);
        cyw43_arch_lwip_end();
    }
    if (!sent)
        return PLAT_EIO;
    return ping.answered ? (int)(us / 1000) : PLAT_ETIMEDOUT;
}

/* ---- the time from a public server (NTP: 48 bytes out, 48 back) ---- */

#define NTP_HOST "time.cloudflare.com"
#define NTP_PORT 123
#define NTP_AGAIN 15000       /* ms without an answer until it is asked again */
#define NTP_DAY 86400000u     /* and after an answer: no clock runs right for ever */
#define NTP_1970 2208988800u  /* its seconds count from 1900 */

static struct {
    struct udp_pcb *pcb;   /* a question is out */
    uint32_t asked;        /* when, ms since power-on */
    uint32_t wait;         /* ms from then to the next question */
    uint32_t mark[2];      /* random; the answer brings it back */
    volatile uint32_t on;  /* the answer: when the power came on, in seconds since 1970 (so it does not get old) */
} ntp;

/* Only what the server sent comes here (udp_connect): its answer to this question, from a server that knows the time. */
static void ntp_answer(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *from, u16_t port)
{
    (void)arg;
    (void)pcb;
    (void)from;
    (void)port;
    uint32_t b[12];
    if (pbuf_copy_partial(p, b, sizeof b, 0) == sizeof b) {
        uint32_t head = lwip_ntohl(b[0]), stratum = head >> 16 & 255;
        if (head >> 30 != 3 && (head >> 24 & 7) == 4 && stratum >= 1 && stratum <= 15 &&
            b[6] == ntp.mark[0] && b[7] == ntp.mark[1])
            ntp.on = lwip_ntohl(b[10]) - NTP_1970 - (uint32_t)(time_us_64() / 1000000);
    }
    pbuf_free(p);
}

static void ntp_ask(const char *name, const ip_addr_t *to, void *asked)
{
    (void)name;
    if (!to || !ntp.pcb || (uintptr_t)asked != ntp.asked)
        return; /* no such name, or a late answer to an older question */
    uint32_t b[12] = { lwip_htonl(0x23000000u) }; /* version 4, from a client */
    b[10] = ntp.mark[0] = get_rand_32();
    b[11] = ntp.mark[1] = get_rand_32();
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, sizeof b, PBUF_RAM);
    if (!p)
        return;
    if (pbuf_take(p, b, sizeof b) == ERR_OK && udp_connect(ntp.pcb, to, NTP_PORT) == ERR_OK)
        udp_send(ntp.pcb, p);
    pbuf_free(p);
}

long long plat_net_time(void)
{
    uint32_t on = ntp.on, ms = to_ms_since_boot(get_absolute_time());
    if (!on && (ms - ntp.asked < ntp.wait || plat_wifi_state() != PLAT_WIFI_UP))
        return 0;
    cyw43_arch_lwip_begin();
    if (ntp.pcb)
        udp_remove(ntp.pcb);
    ntp.pcb = NULL;
    ntp.on = 0;
    ntp.asked = ms;
    ntp.wait = on ? NTP_DAY : NTP_AGAIN;
    if (!on && (ntp.pcb = udp_new()) != NULL) {
        ip_addr_t to;
        udp_recv(ntp.pcb, ntp_answer, NULL);
        if (dns_gethostbyname(NTP_HOST, &to, ntp_ask, (void *)(uintptr_t)ms) == ERR_OK)
            ntp_ask(NTP_HOST, &to, (void *)(uintptr_t)ms); /* the address was known already */
    }
    cyw43_arch_lwip_end();
    return on ? on + (uint32_t)(time_us_64() / 1000000) : 0;
}

unsigned plat_millis(void)
{
    return to_ms_since_boot(get_absolute_time());
}

void plat_sleep(unsigned ms)
{
    sleep_ms(ms);
}

/* ---- one TCP connection (ssh). Arriving data stays in lwIP's buffers until it
 * is read, so a slow screen slows the sender instead of losing bytes. ---- */

static struct {
    struct tcp_pcb *pcb;
    struct pbuf *rx;
    ip_addr_t addr;
    volatile int resolved, connected, closed;
    uintptr_t lookup;
} net_tcp;

static void tcp_named(const char *name, const ip_addr_t *addr, void *arg)
{
    (void)name;
    if ((uintptr_t)arg != net_tcp.lookup)
        return;
    if (addr)
        net_tcp.addr = *addr;
    net_tcp.resolved = addr ? 1 : -1;
}

static err_t tcp_open_done(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    (void)pcb;
    net_tcp.connected = err == ERR_OK;
    return ERR_OK;
}

static err_t tcp_data(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    (void)pcb;
    (void)err;
    if (!p)
        net_tcp.closed = 1;
    else if (net_tcp.rx)
        pbuf_cat(net_tcp.rx, p);
    else
        net_tcp.rx = p;
    return ERR_OK;
}

static void tcp_broke(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    net_tcp.pcb = NULL; /* lwIP has already freed it */
    net_tcp.closed = 1;
}

void plat_tcp_close(void)
{
    if (!radio)
        return;
    cyw43_arch_lwip_begin();
    if (net_tcp.pcb) {
        tcp_arg(net_tcp.pcb, NULL);
        tcp_recv(net_tcp.pcb, NULL);
        tcp_err(net_tcp.pcb, NULL);
        if (tcp_close(net_tcp.pcb) != ERR_OK)
            tcp_abort(net_tcp.pcb);
    }
    if (net_tcp.rx)
        pbuf_free(net_tcp.rx);
    net_tcp.pcb = NULL;
    net_tcp.rx = NULL;
    cyw43_arch_lwip_end();
}

int plat_tcp_open(const char *host, int port)
{
    if (plat_wifi_state() != PLAT_WIFI_UP)
        return PLAT_ENODEV;
    plat_tcp_close();
    net_tcp.resolved = net_tcp.connected = net_tcp.closed = 0;
    cyw43_arch_lwip_begin();
    err_t err = dns_gethostbyname(host, &net_tcp.addr, tcp_named, (void *)++net_tcp.lookup);
    cyw43_arch_lwip_end();
    if (err == ERR_OK)
        net_tcp.resolved = 1;
    else if (err != ERR_INPROGRESS)
        return PLAT_ENOENT;
    for (int i = 0; !net_tcp.resolved && i < 500; i++)
        sleep_ms(10);
    if (net_tcp.resolved != 1)
        return PLAT_ENOENT;
    cyw43_arch_lwip_begin();
    net_tcp.pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (net_tcp.pcb) {
        tcp_recv(net_tcp.pcb, tcp_data);
        tcp_err(net_tcp.pcb, tcp_broke);
        tcp_nagle_disable(net_tcp.pcb);
        err = tcp_connect(net_tcp.pcb, &net_tcp.addr, (u16_t)port, tcp_open_done);
    }
    cyw43_arch_lwip_end();
    for (int i = 0; net_tcp.pcb && err == ERR_OK && !net_tcp.connected && !net_tcp.closed && i < 1000; i++)
        sleep_ms(10);
    if (net_tcp.connected)
        return PLAT_OK;
    plat_tcp_close();
    return PLAT_ETIMEDOUT;
}

/* In pieces, as room comes free; gives up after 10 s with none. */
int plat_tcp_send(const void *p, size_t n)
{
    const char *at = p;
    absolute_time_t until = make_timeout_time_ms(10000);
    while (n) {
        size_t k = 0;
        cyw43_arch_lwip_begin();
        int gone = !net_tcp.pcb;
        if (!gone) {
            k = n < tcp_sndbuf(net_tcp.pcb) ? n : tcp_sndbuf(net_tcp.pcb);
            if (k && tcp_write(net_tcp.pcb, at, (u16_t)k, TCP_WRITE_FLAG_COPY) != ERR_OK)
                k = 0; /* its queue is full: later */
            tcp_output(net_tcp.pcb);
        }
        cyw43_arch_lwip_end();
        if (gone || (!k && time_reached(until)))
            return PLAT_EIO;
        if (k) {
            at += k;
            n -= k;
            until = make_timeout_time_ms(10000);
        } else {
            sleep_ms(1);
        }
    }
    return PLAT_OK;
}

long plat_tcp_recv(void *p, size_t n, int ms)
{
    absolute_time_t until = make_timeout_time_ms((uint32_t)ms);
    for (;;) {
        u16_t got = 0;
        cyw43_arch_lwip_begin();
        if (net_tcp.rx) {
            got = pbuf_copy_partial(net_tcp.rx, p, (u16_t)(n < 0xFFFF ? n : 0xFFFF), 0);
            net_tcp.rx = pbuf_free_header(net_tcp.rx, got);
            if (net_tcp.pcb)
                tcp_recved(net_tcp.pcb, got);
        }
        cyw43_arch_lwip_end();
        if (got)
            return got;
        if (net_tcp.closed)
            return -1;
        if (time_reached(until))
            return 0;
        sleep_us(200);
    }
}

/* ---- the listening side (share): callers wait here until they send something, so a silent one blocks nobody ---- */

enum { WAITING = 4 };
static struct tcp_pcb *listener;
static struct waiting {
    struct tcp_pcb *pcb; /* NULL: free */
    struct pbuf *rx;
    unsigned since;
    int closed;
} waiting[WAITING];

static err_t wait_data(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    struct waiting *w = arg;
    (void)pcb;
    (void)err;
    if (!p)
        w->closed = 1;
    else if (w->rx)
        pbuf_cat(w->rx, p);
    else
        w->rx = p;
    return ERR_OK;
}

static void forget(struct waiting *w)
{
    if (w->rx)
        pbuf_free(w->rx);
    memset(w, 0, sizeof *w);
}

static void wait_broke(void *arg, err_t err)
{
    (void)err;
    forget(arg); /* lwIP has already freed the pcb */
}

static void drop(struct waiting *w)
{
    tcp_arg(w->pcb, NULL);
    tcp_recv(w->pcb, NULL);
    tcp_err(w->pcb, NULL);
    tcp_abort(w->pcb);
    forget(w);
}

static err_t caller(void *arg, struct tcp_pcb *pcb, err_t err)
{
    struct waiting *w = NULL, *silent = NULL;
    (void)arg;
    if (err != ERR_OK || !pcb)
        return ERR_VAL;
    for (int i = 0; i < WAITING && !w; i++) {
        if (!waiting[i].pcb)
            w = &waiting[i];
        else if (!waiting[i].rx && (!silent || (int)(waiting[i].since - silent->since) < 0))
            silent = &waiting[i];
    }
    if (!w && silent)
        drop(w = silent);
    if (!w) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    w->pcb = pcb;
    w->since = plat_millis();
    tcp_arg(pcb, w);
    tcp_recv(pcb, wait_data);
    tcp_err(pcb, wait_broke);
    return ERR_OK;
}

void plat_tcp_unlisten(void)
{
    if (!radio)
        return;
    cyw43_arch_lwip_begin();
    for (int i = 0; i < WAITING; i++)
        if (waiting[i].pcb)
            drop(&waiting[i]);
    if (listener)
        tcp_close(listener);
    listener = NULL;
    cyw43_arch_lwip_end();
}

int plat_tcp_listen(int port, char ip[16])
{
    if (plat_wifi_state() != PLAT_WIFI_UP)
        return PLAT_ENODEV;
    plat_tcp_close();
    cyw43_arch_lwip_begin();
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (pcb) {
        ip_set_option(pcb, SOF_REUSEADDR);
        if (tcp_bind(pcb, IP4_ADDR_ANY, (u16_t)port) == ERR_OK)
            listener = tcp_listen(pcb);
        if (listener)
            tcp_accept(listener, caller);
        else
            tcp_close(pcb);
    }
    cyw43_arch_lwip_end();
    plat_wifi_ip(ip);
    return listener ? port : PLAT_EIO;
}

int plat_tcp_accept(int ms)
{
    absolute_time_t until = make_timeout_time_ms((uint32_t)ms);
    plat_tcp_close();
    for (;;) {
        struct waiting *w = NULL;
        cyw43_arch_lwip_begin();
        for (int i = 0; i < WAITING; i++)
            if (waiting[i].pcb && (waiting[i].rx || waiting[i].closed) && (!w || (int)(waiting[i].since - w->since) < 0))
                w = &waiting[i];
        if (w) {
            net_tcp.pcb = w->pcb;
            net_tcp.rx = w->rx;
            net_tcp.closed = w->closed;
            tcp_arg(w->pcb, NULL);
            tcp_recv(w->pcb, tcp_data);
            tcp_err(w->pcb, tcp_broke);
            memset(w, 0, sizeof *w);
        }
        cyw43_arch_lwip_end();
        if (w)
            return 1;
        if (time_reached(until))
            return 0;
        sleep_ms(2);
    }
}

int plat_random(void *p, size_t n)
{
    unsigned char *out = p;
    while (n) {
        uint64_t r = get_rand_64();
        size_t k = n < sizeof r ? n : sizeof r;
        memcpy(out, &r, k);
        out += k;
        n -= k;
    }
    return PLAT_OK;
}

static int pending = -1; /* a byte plat_key_ready took */

static int take_pending(void)
{
    int c = pending;
    pending = -1;
    return c;
}

int plat_poll_byte(void)
{
    if (pending >= 0)
        return take_pending();
    int c = getchar_timeout_us(0);
    return c < 0 ? -1 : c;
}

/* ---- keys ---- */

static int read_byte(int timeout_ms);
int plat_read_byte(int timeout_ms)
{
    if (timeout_ms <= 0 && !plat_key_ready(0))
        return -1;
    return read_byte(timeout_ms);
}

static int read_byte(int timeout_ms)
{
    int c;
    if (pending >= 0)
        return take_pending();
    do {
        c = getchar_timeout_us(timeout_ms < 0 ? 100000u : (uint32_t)timeout_ms * 1000u);
        if (c < 0 && timeout_ms < 0)
            net_tick();
    } while (c < 0 && timeout_ms < 0);
    return c < 0 ? -1 : c;
}

int plat_read_key(void)
{
    return keys_read(read_byte);
}

int plat_key_ready(int ms)
{
    if (pending < 0) {
        int c = getchar_timeout_us((uint32_t)ms * 1000u);
        if (c >= 0)
            pending = c;
        else
            net_tick();
    }
    return pending >= 0;
}

/* The always-on timer: it should keep counting while the video player runs (not checked on the board). */
long long plat_time(void)
{
    struct timespec t = { 0, 0 };
    if (!aon_timer_is_running())
        aon_timer_start(&t);
    aon_timer_get_time(&t);
    return (long long)t.tv_sec;
}

void plat_time_set(long long to)
{
    struct timespec t = { (time_t)to, 0 };
    if (!aon_timer_is_running())
        aon_timer_start(&t);
    else
        aon_timer_set_time(&t);
}

/* On the screen, and over USB (top line, inverse, bell) for whoever types through a computer. */
int plat_screen_row(int row, char *out, int max) { return console_row(row, out, max); }
int plat_scroll(int pages) { return console_scroll(pages); }
int plat_screen_reply(char *out, int max) { return console_reply(out, max); }
int plat_screen_app_keys(void) { return console_app_keys(); }

void plat_banner(const char *text)
{
    console_banner(text);
    if (!text)
        return;
    stdio_put_string("\x1b" "7\x1b[1;1H\x1b[7m", 12, false, false);
    stdio_put_string(text, (int)strlen(text), false, false);
    stdio_put_string("\x1b[0m\x1b" "8\a", 7, false, false);
}

void plat_status(const char *text) { console_status(text); }

int plat_brightness(int percent)
{
    unsigned slice = pwm_gpio_to_slice_num(PIN_BL);
    gpio_set_function(PIN_BL, GPIO_FUNC_PWM);
    pwm_set_wrap(slice, 999);
    pwm_set_gpio_level(PIN_BL, (uint16_t)(percent * 10));
    pwm_set_enabled(slice, true);
    return PLAT_OK;
}

void plat_write(const char *s, size_t n)
{
    stdio_put_string(s, (int)n, false, true); /* dropped if no computer listens */
    console_write(s, n);
}

void plat_screen_size(int *rows, int *cols)
{
    *rows = CON_ROWS;
    *cols = CON_COLS;
}

/* ---- yt: the player is a program of its own, it needs almost all the RAM ---- */

static void jump_to(uint32_t program)
{
    const uint32_t *v = (const uint32_t *)(XIP_BASE + program);
    for (int i = 0; i < 2; i++) {
        nvic_hw->icer[i] = ~0u;
        nvic_hw->icpr[i] = ~0u;
    }
    scb_hw->vtor = XIP_BASE + program;
    __asm volatile("msr msplim, %0\n msr msp, %1\n bx %2" :: "r"(0), "r"(v[0]), "r"(v[1]));
}

/* The player (it has the TLS and the memory) searches: note "SRC1", the page digit, the words ("" or only a mark: it asks for them). */
/* Leave USB long enough that the computer sees it, else it may keep talking to a device that is gone */
void plat_restart(void)
{
    sound_stop(); /* the headphones stay connected between apps; a restart ends the link properly */
    bt_bye();
    stdio_flush();
    busy_wait_ms(100);
    tud_disconnect();
    busy_wait_ms(150);
    watchdog_reboot(0, 0, 1);
}

static int put_note(const uint8_t *note)
{
    flash_op op = { URL_AT, NULL };
    if (flash_safe_execute(run_flash_op, &op, 1000) != PICO_OK)
        return PLAT_EIO;
    for (uint32_t i = 0; i < FFS_SECTOR; i += FFS_PAGE) {
        flash_op page = { URL_AT + i, note + i };
        if (flash_safe_execute(run_flash_op, &page, 1000) != PICO_OK)
            return PLAT_EIO;
    }
    return PLAT_OK;
}

void plat_queue_clear(void)
{
    flash_op gone = { QUE_AT, NULL };
    if (!memcmp(IN_FLASH(QUE_AT), "QUE1", 4))
        flash_safe_execute(run_flash_op, &gone, 1000);
}

static const struct guest *guest_there(int slot);

/* what plat_search and plat_video leave for the player; never both at once: each ends in a restart or an error */
static uint8_t note[FFS_SECTOR];

void plat_search(const char *query)
{
    const uint32_t *v = (const uint32_t *)(XIP_BASE + PLAYER_AT);
    if (guest_there(0) || v[1] - (XIP_BASE + PLAYER_AT) >= 0xEF000u || strlen(query) > 96)
        return;
    memset(note, 0, sizeof note);
    memcpy(note, "SRC1", 4);
    note[4] = '0'; /* the first page */
    strcpy((char *)note + 5, query);
    if (put_note(note) != PLAT_OK)
        return;
    watchdog_hw->scratch[0] = PLAY_MAGIC;
    plat_restart();
    for (;;)
        tight_loop_contents();
}

int plat_video(const char *url)
{
    const uint32_t *v = (const uint32_t *)(XIP_BASE + PLAYER_AT);
    if (guest_there(0) || v[1] - (XIP_BASE + PLAYER_AT) >= 0xEF000u)
        return PLAT_ENOENT;
    memset(note, 0, sizeof note);
    memcpy(note, "URL1", 4); /* then the address and zeros */
    if (!ytlink(url, (char *)note + 4, sizeof note - 5)) /* the player asks YouTube for the address itself */
        return PLAT_EINVAL;
    stdio_put_string("\033]7777;snd;", 11, false, false); /* if a computer listens, it plays the sound; no answer is awaited */
    stdio_put_string((char *)note + 4, (int)strlen((char *)note + 4), false, false);
    stdio_put_string("\a", 1, false, false);
    if (put_note(note) != PLAT_OK)
        return PLAT_EIO;
    /* no list to come back to */
    flash_op gone = { RET_AT, NULL };
    if (flash_safe_execute(run_flash_op, &gone, 1000) != PICO_OK)
        return PLAT_EIO;
    watchdog_hw->scratch[0] = PLAY_MAGIC;
    plat_restart();
    for (;;)
        tight_loop_contents();
}

#define APP_JUMP 0x61707000u /* in watchdog scratch 0: start the player with the words at ARGS_AT */

static const uint32_t app_at[PLAT_APPS] = { PLAYER_AT, BROWSER_AT, GUEST_AT, MUSIC_AT };
static const uint32_t app_size[PLAT_APPS] = { BROWSER_AT - PLAYER_AT, MUSIC_AT - BROWSER_AT, GUEST_SIZE, BROWSER_END - MUSIC_AT };

/* The label of the player, if it can start: its stack is in RAM, its entry in its slot. */
static const struct app_label *player_there(void)
{
    const uint32_t *v = (const uint32_t *)(XIP_BASE + PLAYER_AT);
    if (v[0] - 0x20000000u > 0x82000u || v[1] - (XIP_BASE + PLAYER_AT) >= app_size[0])
        return NULL;
    return app_label_in(v, app_size[0]);
}

/* The C library's setjmp (core.c) asks for it; the real one brings the C++ unwinder, 4 KB of RAM. */
void __aeabi_unwind_cpp_pr0(void);
void __aeabi_unwind_cpp_pr0(void) {}

static char *heap_top;
static uintptr_t heap_end = GUEST_RAM;

/* The heap (replaces the SDK's _sbrk) ends where the apps' RAM starts, so an open app or editor is never overwritten. */
void *_sbrk(int incr)
{
    extern char end; /* the linker's: after all static data */
    char *was = heap_top ? heap_top : &end;
    if ((uintptr_t)was + incr > heap_end)
        return (void *)-1;
    heap_top = was + incr;
    return was;
}

int plat_app_memory(uintptr_t from)
{
    if (from < GUEST_RAM_LOW || from > GUEST_RAM || (uintptr_t)sbrk(0) > from)
        return 0;
    heap_end = from;
    return 1;
}

/* What pico/CMakeLists.txt puts together in .bss: nl, lang, find, ssh. */
void *plat_lend(size_t *n)
{
    extern char __lend_start__[], __lend_end__[];
    *n = (size_t)(__lend_end__ - __lend_start__);
    return __lend_start__;
}

static void (*core1_app)(void);

static void core1_first(void)
{
    multicore_lockout_victim_init(); /* so that flash_safe_execute holds this core */
    core1_app();
    for (;;)
        __wfe();
}

int plat_core1_start(void (*fn)(void), uint32_t *stack, size_t bytes)
{
    plat_core1_stop();
    core1_app = fn;
    multicore_launch_core1_with_stack(core1_first, stack, bytes);
    while (!multicore_lockout_victim_is_initialized(1))
        tight_loop_contents();
    core1_on = 1;
    return 1;
}

void plat_core1_stop(void)
{
    if (core1_on) {
        core1_on = 0;
        multicore_reset_core1();
    }
}

/* The C library calls these two around every use of the heap, one pair inside another at times. The radio's interrupt takes
 * and gives back memory too, so it must not come in the middle of a malloc of the program: a mutex would wait for ever there. */
#if PICO_USE_MALLOC_MUTEX
#error "the radio's interrupt uses the heap: a mutex around malloc hangs it (__malloc_lock below is the lock)"
#endif
static uint32_t heap_irq;
static int heap_deep;
void __malloc_lock(struct _reent *r)
{
    uint32_t irq = save_and_disable_interrupts();
    (void)r;
    if (!heap_deep++)
        heap_irq = irq;
}

void __malloc_unlock(struct _reent *r)
{
    (void)r;
    if (!--heap_deep)
        restore_interrupts(heap_irq);
}

/* The memory of lwIP's packets (lwipopts.h), with the limits its fixed blocks had, so a flood of packets cannot take what TLS
 * needs, and packets that come in leave 16 KB for what goes out. lwIP takes NULL for "full": the packet is lost and sent
 * again. Always called with the lwIP lock held, so the sum needs no lock of its own. */
enum { NET_MAX = 64 * 1024, NET_OUT = 16 * 1024 };
static size_t net_used;

void *net_malloc(size_t n)
{
    void *p = net_used + n > NET_MAX ? NULL : malloc(n);
    if (p)
        net_used += malloc_usable_size(p);
    return p;
}

/* what the Wi-Fi driver calls in place of pbuf_alloc(..., PBUF_POOL) */
struct pbuf *net_packet_in(pbuf_layer layer, u16_t n, pbuf_type type)
{
    struct pbuf *p = net_used + n > NET_MAX - NET_OUT ? NULL : pbuf_alloc(layer, n, PBUF_RAM);
    (void)type;
    if (!p)
        pbuf_free_ooseq_pending = 1; /* lwIP drops what came too early, or the missing packet would never find room */
    return p;
}

void *net_calloc(size_t count, size_t n) /* lwIP asks with small, fixed numbers */
{
    void *p = net_malloc(count * n);
    return p ? memset(p, 0, count * n) : NULL;
}

void net_free(void *p)
{
    net_used -= malloc_usable_size(p); /* 0 for NULL */
    free(p);
}

_Static_assert(PLAT_LENT <= GUEST_RAM_END - GUEST_RAM, "the lent RAM is the apps' RAM");
void *plat_lent(void)
{
    return (void *)GUEST_RAM;
}

size_t plat_ram_free(void)
{
    return GUEST_RAM_END - (uintptr_t)sbrk(0);
}

/* The app that runs inside picoos from this slot, or NULL: it must be whole, use only calls we have, and only its own RAM. */
static const struct guest *guest_there(int slot)
{
    if (slot < 0 || slot >= PLAT_APPS)
        return NULL;
    const struct guest *g = (const struct guest *)(XIP_BASE + app_at[slot]);
    uintptr_t run = (uintptr_t)g->run, data = (uintptr_t)g->data, data_end = (uintptr_t)g->data_end;
    uintptr_t bss = (uintptr_t)g->bss, bss_end = (uintptr_t)g->bss_end;
    if (memcmp(g->label.magic, APP_MAGIC, sizeof APP_MAGIC) || g->calls > CORE_CALLS ||
        run - (XIP_BASE + app_at[slot]) >= app_size[slot] || data < GUEST_RAM_LOW || data_end < data || bss < data_end ||
        bss_end < bss || bss_end > GUEST_RAM_END)
        return NULL;
    return g;
}

int plat_app(int slot, struct app_label *out)
{
    const struct guest *g = guest_there(slot);
    const struct app_label *l = g ? &g->label : slot == 0 ? player_there() : NULL;
    if (l)
        *out = *l;
    return l != NULL;
}

int plat_app_inside(int slot)
{
    return guest_there(slot) != NULL;
}

int plat_app_run(int slot, const char *words)
{
    static uint8_t page[FFS_PAGE];
    if (slot || guest_there(0))
        return guest_there(slot) ? core_run(guest_there(slot), words) : PLAT_ENOENT;
    if (!player_there() || strlen(words) >= sizeof page - 4)
        return PLAT_ENOENT;
    memset(page, 0, sizeof page);
    memcpy(page, "ARG1", 4);
    strcpy((char *)page + 4, words);
    flash_op gone = { ARGS_AT, NULL }, put = { ARGS_AT, page };
    if (flash_safe_execute(run_flash_op, &gone, 1000) != PICO_OK ||
        flash_safe_execute(run_flash_op, &put, 1000) != PICO_OK)
        return PLAT_EIO;
    watchdog_hw->scratch[0] = APP_JUMP;
    plat_restart();
    for (;;)
        tight_loop_contents();
}

int plat_browse(const char *what)
{
    return plat_app_run(1, what);
}

static union { struct page_note note; uint8_t bytes[3 * FFS_PAGE]; } opened;
_Static_assert(sizeof(struct page_note) <= sizeof opened.bytes, "the note fits");

int plat_browse_video(const char *url, const char *page, unsigned long skip, long y)
{
    if (strlen(page) >= sizeof opened.note.url)
        return PLAT_EIO;
    memset(&opened, 0, sizeof opened);
    memcpy(opened.note.magic, "BRW1", 4);
    opened.note.skip = skip;
    opened.note.y = y;
    strcpy(opened.note.url, page);
    flash_op op = { PAGE_AT, NULL };
    int err = flash_safe_execute(run_flash_op, &op, 1000);
    for (uint32_t i = 0; !err && i < sizeof opened.bytes; i += FFS_PAGE) {
        flash_op part = { PAGE_AT + i, opened.bytes + i };
        err = flash_safe_execute(run_flash_op, &part, 1000);
    }
    if (err)
        return PLAT_EIO;
    watchdog_hw->scratch[2] = BROWSE_MAGIC;
    err = plat_video(url);
    watchdog_hw->scratch[2] = 0;
    return err;
}

/* The video is over: the browser again, on "\x02SKIP Y ADDRESS". */
static void browse_back(void)
{
    const struct page_note *n = (const struct page_note *)IN_FLASH(PAGE_AT);
    if (!memcmp(n->magic, "BRW1", 4) && memchr(n->url, 0, sizeof n->url)) {
        snprintf((char *)opened.bytes, sizeof opened.bytes, "\x02%lu %ld %s", n->skip, n->y, n->url);
        plat_browse((const char *)opened.bytes);
    }
}

int main(void)
{
    if (watchdog_hw->scratch[0] == APP_JUMP) {
        watchdog_hw->scratch[0] = 0;
        if (player_there())
            jump_to(PLAYER_AT);
    }
    if (watchdog_hw->scratch[0] == PLAY_MAGIC) {
        watchdog_hw->scratch[0] = 0;
        jump_to(PLAYER_AT);
    }
    int back = watchdog_hw->scratch[2] == BROWSE_MAGIC;
    watchdog_hw->scratch[2] = 0;
    plat_init(NULL);
    net_boot();
    bt_boot();
    if (back)
        browse_back();
    for (;;)
        shell_run();
}
