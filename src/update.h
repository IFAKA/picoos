/* update.c: a new picoos, player and browser, fetched by the Pico itself. */
#ifndef PICOOS_UPDATE_H
#define PICOOS_UPDATE_H
#include "swap.h"

extern const struct swap_flash update_flash;
void update_cmd(const char *path, const char *shown_name); /* path NULL: from the address in /.update */
void update_boot(void); /* before the first prompt: keeps a new version or goes back */
#endif
