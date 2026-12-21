/* Sending pixels to the screen in the background (Pico only). */
#ifndef PICO_LCD_H
#define PICO_LCD_H

#include <stddef.h>
#include <stdint.h>

void pico_lcd_start(const uint8_t *px, size_t n); /* after command 0x2C; returns at once */
void pico_lcd_wait(void);                         /* until the pixels are out */

#endif
