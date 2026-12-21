/* Flash layout. picoos keeps its files from 2 MB up, and the Wi-Fi name and password at 3 MB. */
#define URL_AT 0x1FF000u     /* "URL1" + address: fetch this on the next start (written by picoos) */
#define RET_AT 0x1FE000u     /* "RET2", page digit, search words: the list the player returns to (written by picoos) */
#define RET_MAGIC 0x79743d33u /* in watchdog scratch 1: picoos shows that list again */
#define NET_AT_OFF 0x300000u /* written by picoos */
#define PLAYER_AT 0x310000u   /* this player; picoos jumps to it */
#define PLAY_MAGIC 0x79743d31u /* in watchdog scratch 0: start the player, not picoos */
#define IN_FLASH(off) ((const unsigned char *)(XIP_BASE+(off)))
void stream_open(void);          /* core 0: join, ask for the video, return at its first byte */
void stream_poll(void);          /* core 0: keep the network moving */
extern unsigned stream_reconnects; /* how many times the connection was opened again */
int stream_get(void *,unsigned); /* core 1: 0 = the video ended */
void back_to_os(void);  /* restart into picoos */
void check_quit(void);  /* back_to_os() if q was typed */
void lcd_bar(int done,int total,int colour);
void stream_seek(unsigned byte); /* core 0, while core 1 is parked: continue from this byte of the file */
void stream_idle(void); /* core 0: nothing is wrong, the player is paused */
void status(const char *); /* a short word on the screen above the picture; "" clears it */
void back_after_error(void); /* back to the list if there is one, else to picoos */
