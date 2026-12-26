/* Flash layout. picoos keeps its files from 1 MB up, and the Wi-Fi name and password at 3 MB. */
#define URL_AT 0x301000u     /* "URL1" + address: fetch this on the next start (written by picoos) */
#define RET_AT 0x302000u     /* "RET2", page digit, search words: the list the player returns to (it writes it; picoos only empties it) */
#define QUE_AT 0x303000u     /* the player's queue: "QUE1" page, then the waiting rows */
#define NET_AT_OFF 0x300000u /* written by picoos */
/* 0x308000..0x30AFFF: the record, marks and spare sector of an update (swap.h); picoos itself starts at 0x1000, after stage0 */
/* 0x30C000, 8 KB: the paired Bluetooth keyboard (BTstack writes it; address in pico/CMakeLists.txt) */
/* 0x30F000: the last router, channel and address (wifi_fast.h, the same file in all three) */
#define PLAYER_AT 0x310000u   /* this player; picoos jumps to it */
#define PLAY_MAGIC 0x79743d31u /* in watchdog scratch 0: start the player, not picoos */
#define BROWSER_AT 0x3A8000u /* the browser (repo ../browser): an app that runs inside picoos, linked here (its Makefile has the same numbers) */
#define BROWSER_END 0x3FF000u
#define MUSIC_AT 0x3E0000u   /* `music` on the headphones (the player repo's music.c): the top of the browser's slot, an app inside picoos */
#define PAGE_AT 0x307000u    /* "BRW1", struct page_note: the page the browser opens again after a video (0x304000-0x307000: the player's album) */
#define BROWSE_MAGIC 0x79743d34u /* in watchdog scratch 2: open the browser again when the player is done */
struct page_note { char magic[4]; unsigned long skip; long y; char url[512]; };
#define IN_FLASH(off) ((const unsigned char *)(XIP_BASE+(off)))
