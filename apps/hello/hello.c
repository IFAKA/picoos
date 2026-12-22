/* The smallest app: shows the words it was started with; q goes back to picoos. Copy this folder to make an app. */
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "hardware/watchdog.h"
#include "picoapp.h"
#include "console.h"
#include "lcd.h"
#include "pico_lcd.h"

APP_LABEL("hello", "example app");

enum { PIN_CS = 17, PIN_SCK = 18, PIN_MOSI = 19, PIN_DC = 20, PIN_RST = 21, PIN_BL = 22 };

/* what the screen code needs from the board */
void lcd_io_sleep(int ms) { sleep_ms((uint32_t)ms); }

void lcd_io_reset(void)
{
    gpio_put(PIN_RST, 0);
    sleep_ms(20);
    gpio_put(PIN_RST, 1);
    sleep_ms(150);
}

void lcd_io_cmd(uint8_t cmd, const uint8_t *data, size_t n)
{
    gpio_put(PIN_CS, 0);
    gpio_put(PIN_DC, 0);
    spi_write_blocking(spi0, &cmd, 1);
    gpio_put(PIN_DC, 1);
    if (n)
        spi_write_blocking(spi0, data, n);
    gpio_put(PIN_CS, 1);
}

void pico_lcd_start(const uint8_t *px, size_t n)
{
    gpio_put(PIN_CS, 0);
    spi_write_blocking(spi0, px, n);
}

void pico_lcd_wait(void) { gpio_put(PIN_CS, 1); }

static void output(uint pin, bool value)
{
    gpio_init(pin);
    gpio_put(pin, value);
    gpio_set_dir(pin, GPIO_OUT);
}

static void say(const char *s) { console_write(s, strlen(s)); }

int main(void)
{
    stdio_init_all();
    spi_init(spi0, 62500000);
    gpio_set_function(PIN_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_MOSI, GPIO_FUNC_SPI);
    output(PIN_CS, 1);
    output(PIN_DC, 1);
    output(PIN_RST, 1);
    output(PIN_BL, 0);
    console_init();
    gpio_put(PIN_BL, 1);
    const char *args = (const char *)(XIP_BASE + ARGS_AT);
    say("hello app. You typed: ");
    if (!memcmp(args, "ARG1", 4))
        say(args + 4);
    say("\r\nq: back to picoos");
    while (getchar_timeout_us(100000) != 'q') /* not any key: the computer sends bytes of its own when it connects */
        ;
    watchdog_hw->scratch[0] = 0;
    watchdog_reboot(0, 0, 1);
    for (;;)
        tight_loop_contents();
}
