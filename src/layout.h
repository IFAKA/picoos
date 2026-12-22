/* Flash layout. picoos keeps its files from 1 MB up, and the Wi-Fi name and password at 3 MB. */
#define URL_AT 0x301000u     /* "URL1" + address: fetch this on the next start (written by picoos) */
#define RET_AT 0x302000u     /* "RET2", page digit, search words: the list the player returns to (written by picoos) */
#define QUE_AT 0x303000u     /* the player's queue: "QUE1" page, then the waiting rows */
#define RET_MAGIC 0x79743d33u /* in watchdog scratch 1: picoos shows that list again */
#define NET_AT_OFF 0x300000u /* written by picoos */
#define PLAYER_AT 0x310000u   /* this player; picoos jumps to it */
#define PLAY_MAGIC 0x79743d31u /* in watchdog scratch 0: start the player, not picoos */
#define IN_FLASH(off) ((const unsigned char *)(XIP_BASE+(off)))
