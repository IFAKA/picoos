/* Flash layout. picoos keeps its files from 1 MB up, and the Wi-Fi name and password at 3 MB. */
#define NET_AT_OFF 0x300000u /* written by picoos */
/* 0x308000..0x30AFFF: the record, marks and spare sector of an update (swap.h); picoos itself starts at 0x1000, after stage0 */
/* 0x30C000, 8 KB: the paired Bluetooth keyboard (BTstack writes it; address in pico/CMakeLists.txt) */
/* 0x30F000: the last router, channel and address (wifi_fast.h, the same file in picoos and the browser) */
#define PLAY_AT 0x310000u    /* `play` (repo ../player), an app that runs inside picoos, linked here (the Makefile has the same numbers) */
#define BROWSER_AT 0x3A8000u /* the browser (repo ../browser), the same way (its Makefile has the same numbers) */
#define BROWSER_END 0x3FF000u
