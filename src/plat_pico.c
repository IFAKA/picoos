/* The Pico 2 W: ILI9341 on SPI0, keys and a copy of the output over USB
 * serial, files in on-board flash. Core 1 runs only during `yt` (video_pico.c). */
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "lwip/dns.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/raw.h"
#include "pico/cyw43_arch.h"
#include "pico/flash.h"
#include "pico/stdio.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"

#include "console.h"
#include "flashfs.h"
#include "keys.h"
#include "lcd.h"
#include "os.h"
#include "pico_lcd.h"

/* wiring, as in console-core/pico/pins.h */
#define PIN_CS 17
#define PIN_SCK 18
#define PIN_MOSI 19
#define PIN_DC 20
#define PIN_RST 21
#define PIN_BL 22

/* 2 MB to 3 MB of the 4 MB flash. The program is below (make pico checks it).
 * The last MB stays free: the UF2's RP2350-E10 block is aimed at the flash end. */
#define FS_OFFSET 0x200000u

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

static void run_flash_op(void *arg) /* interrupts are off here */
{
    const flash_op *op = arg;
    if (op->page)
        flash_range_program(FS_OFFSET + op->off, op->page, FFS_PAGE);
    else
        flash_range_erase(FS_OFFSET + op->off, FFS_SECTOR);
}

const uint8_t *flash_base(void)
{
    return (const uint8_t *)(XIP_BASE + FS_OFFSET);
}

int flash_erase(uint32_t off)
{
    flash_op op = { off, NULL };
    return flash_safe_execute(run_flash_op, &op, 1000) != PICO_OK;
}

int flash_program(uint32_t off, const uint8_t *page)
{
    flash_op op = { off, page };
    return flash_safe_execute(run_flash_op, &op, 1000) != PICO_OK;
}

/* ---- plat.h ---- */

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

static int radio_on(void)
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
    if (!radio_on())
        return PLAT_EIO;
    int state = plat_wifi_state();
    if (state == PLAT_WIFI_UP || state == PLAT_WIFI_JOINING)
        plat_wifi_leave();
    uint32_t auth = pass[0] ? CYW43_AUTH_WPA2_MIXED_PSK : CYW43_AUTH_OPEN;
    return cyw43_arch_wifi_connect_async(ssid, pass[0] ? pass : NULL, auth) ? PLAT_EIO : PLAT_OK;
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

unsigned plat_millis(void)
{
    return to_ms_since_boot(get_absolute_time());
}

void plat_sleep(unsigned ms)
{
    sleep_ms(ms);
}

/* ---- keys ---- */

static int read_byte(int timeout_ms)
{
    int c;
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

int main(void)
{
    plat_init(NULL);
    net_boot();
    for (;;)
        shell_run();
}
