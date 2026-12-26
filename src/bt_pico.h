#ifndef BT_PICO_H
#define BT_PICO_H
#include <stdint.h>
int pico_radio_on(void); /* plat_pico.c: starts the Wi-Fi + Bluetooth chip once; 0 = failed */
void bt_boot(void);      /* waits for the saved keyboard, if there is one */
int bt_on(void);         /* starts Bluetooth once; 0 = failed */
/* The headphones `bt sound` paired: their address and name. 0: none. Under the lwIP lock, after bt_on(). */
int bt_sound_saved(uint8_t addr[6], char name[32]);
void bt_services(void);  /* what sound_pico.c and mic_pico.c both offer their service through; under the lwIP lock */
void bt_bye(void);       /* before a restart: a keyboard left without a word takes long to come back */
#endif
