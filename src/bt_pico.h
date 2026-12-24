#ifndef BT_PICO_H
#define BT_PICO_H
int pico_radio_on(void); /* plat_pico.c: starts the Wi-Fi + Bluetooth chip once; 0 = failed */
void bt_boot(void);      /* waits for the saved keyboard, if there is one */
void bt_bye(void);       /* before a restart: a keyboard left without a word takes long to come back */
#endif
