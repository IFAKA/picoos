/* Text console on the LCD: 53x30 cells of 6x8 pixels. Understands exactly what
 * the OS emits: \r \n \t and ESC [ K, C, H, J, m (0, 7), ?25h/l, ?1049h/l. */
#ifndef CONSOLE_H
#define CONSOLE_H

#include <stddef.h>

#define CON_COLS 53
#define CON_ROWS 30

void console_init(void);
void console_redraw(void); /* after something else drew on the screen */
void console_hold(int on); /* an app draws the screen: the console only remembers, and draws again when it is over */
void console_banner(const char *text); /* over row 0 until NULL; the cells stay */
void console_status(const char *text); /* in the top right corner until NULL; the cells stay */
int console_reply(char *out, int max); /* see plat_screen_reply */
int console_app_keys(void);
int console_row(int row, char *out, int max); /* see plat_screen_row */
int console_scroll(int pages);                /* see plat_scroll */
void console_write(const char *s, size_t n); /* redraws changed cells on return */

#endif
