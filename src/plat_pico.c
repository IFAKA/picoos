/* The Pico 2 W: ILI9341 on SPI0, keys and a copy of the output over USB
 * serial, files in on-board flash. Core 1 is never started. */
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "pico/flash.h"
#include "pico/stdio.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"

#include "console.h"
#include "flashfs.h"
#include "keys.h"
#include "lcd.h"
#include "os.h"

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
    console_init();
    gpio_put(PIN_BL, 1);
    flashfs_mount();
    return PLAT_OK;
}

void plat_shutdown(void)
{
}

static int read_byte(int timeout_ms)
{
    int c;
    do
        c = getchar_timeout_us(timeout_ms < 0 ? 100000u : (uint32_t)timeout_ms * 1000u);
    while (c < 0 && timeout_ms < 0);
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
    for (;;)
        shell_run();
}
