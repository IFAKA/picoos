#include "lcd.h"

#define MADCTL 0x60 /* landscape; same value and short init that work on this module in console-core */

static void area(int x, int y, int w, int h)
{
    uint8_t c[4] = { (uint8_t)(x >> 8), (uint8_t)x, (uint8_t)((x + w - 1) >> 8), (uint8_t)(x + w - 1) };
    uint8_t r[4] = { (uint8_t)(y >> 8), (uint8_t)y, (uint8_t)((y + h - 1) >> 8), (uint8_t)(y + h - 1) };
    lcd_io_cmd(0x2A, c, 4);
    lcd_io_cmd(0x2B, r, 4);
}

void lcd_window(int x, int y, int w, int h)
{
    area(x, y, w, h);
    lcd_io_cmd(0x2C, 0, 0); /* what follows, with data/command high, is pixels */
}

void lcd_blit(int x, int y, int w, int h, const uint8_t *px)
{
    area(x, y, w, h);
    lcd_io_cmd(0x2C, px, (size_t)w * (size_t)h * 2);
}

void lcd_init(void)
{
    static const uint8_t bits16 = 0x55, madctl = MADCTL;
    static const uint8_t black[LCD_W * 2 * 8];
    lcd_io_reset();
    lcd_io_cmd(0x01, 0, 0); /* software reset */
    lcd_io_sleep(150);
    lcd_io_cmd(0x11, 0, 0); /* sleep out */
    lcd_io_sleep(120);
    lcd_io_cmd(0x3A, &bits16, 1);
    lcd_io_cmd(0x36, &madctl, 1);
    for (int y = 0; y < LCD_H; y += 8)
        lcd_blit(0, y, LCD_W, 8, black);
    lcd_io_cmd(0x29, 0, 0); /* display on */
    lcd_io_sleep(20);
}
