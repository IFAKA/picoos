/* Flash layout. picoos keeps its files from 1 MB up, and the Wi-Fi name and password at 3 MB. */
#define URL_AT 0x301000u     /* "URL1" + address: fetch this on the next start (written by picoos) */
#define RET_AT 0x302000u     /* "RET2", page digit, search words: the list the player returns to (written by picoos) */
#define QUE_AT 0x303000u     /* the player's queue: "QUE1" page, then the waiting rows */
#define RET_MAGIC 0x79743d33u /* in watchdog scratch 1: picoos shows that list again */
#define NET_AT_OFF 0x300000u /* written by picoos */
/* 0x30C000, 8 KB: the paired Bluetooth keyboard (BTstack writes it; address in pico/CMakeLists.txt) */
/* 0x30F000: the last router, channel and address (wifi_fast.h, the same file in all three) */
#define PLAYER_AT 0x310000u   /* this player; picoos jumps to it */
#define PLAY_MAGIC 0x79743d31u /* in watchdog scratch 0: start the player, not picoos */
#define BROWSER_AT 0x398000u /* the browser (repo ../browser, its pico/layout.h has the same numbers) */
#define BROWSER_END 0x3FF000u
#define PAGE_AT 0x303000u    /* "BRW1", struct page_note: the page it opens (written by picoos, or by the browser before a video) */
#define BROWSE_MAGIC 0x79743d34u /* in watchdog scratch 0: start the browser; in scratch 2: start it when the player is done */
struct page_note { char magic[4]; unsigned long skip; long y; char url[512]; };
#define IN_FLASH(off) ((const unsigned char *)(XIP_BASE+(off)))
