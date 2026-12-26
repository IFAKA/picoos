/* Everything the OS needs from the machine. plat_posix.c implements it on a
 * host; plat_pico.c will implement it on the Pico 2 W.
 *
 * Paths are absolute inside the sandbox ("/", "/a/b") and already normalized:
 * no ".", "..", or empty parts. An implementation must still never leave the
 * sandbox. */
#ifndef PLAT_H
#define PLAT_H

#include <stddef.h>
#include <stdint.h>

/* Keys: 0..255 are raw bytes (including control codes); the rest are below. */
enum {
    KEY_EOF = -1,
    KEY_UP = 256, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END,
    KEY_DELETE, KEY_ENTER, KEY_BACKSPACE, KEY_NONE, KEY_WORD_LEFT, KEY_WORD_RIGHT,
    KEY_PAGE_UP, KEY_PAGE_DOWN, /* PageUp, PageDown, or Shift and Up, Down */
    KEY_LETTER = 0x1000 /* + its Unicode value: a letter or sign typed with Alt */
};

enum {
    PLAT_OK = 0, PLAT_ENOENT = -1, PLAT_EEXIST = -2, PLAT_ENOTDIR = -3,
    PLAT_EISDIR = -4, PLAT_ENOTEMPTY = -5, PLAT_EACCES = -6, PLAT_ENOSPC = -7,
    PLAT_ENAMETOOLONG = -8, PLAT_ELINK = -9, PLAT_EINVAL = -10, PLAT_EIO = -11,
    PLAT_ENODEV = -12, PLAT_ETIMEDOUT = -13
};

enum { PLAT_FILE, PLAT_DIR, PLAT_OTHER };
enum { PLAT_READ, PLAT_CREATE_NEW };

typedef struct {
    int type;
    long size;
} plat_info;

typedef void (*plat_list_fn)(const char *name, const plat_info *info, void *ctx);

int plat_init(const char *root);
void plat_shutdown(void);

int plat_read_key(void); /* blocks */
int plat_key_ready(int ms); /* 1 when plat_read_key has something within ms */

/* Seconds since 1970 in local time. Below 10^9 the date was never set: it counts from power-on. */
long long plat_time(void);
void plat_time_set(long long t);
long long plat_net_time(void); /* UTC from a time server, once a day, else 0; does not wait, asks again by itself */
void plat_banner(const char *text); /* over the top row until NULL */
void plat_status(const char *text); /* in the top right corner of the Pico's screen until NULL; nothing elsewhere */
int plat_brightness(int percent);   /* 5..100; PLAT_ENODEV without a backlight */
void plat_write(const char *s, size_t n);
void plat_screen_size(int *rows, int *cols);
/* For ssh, where this screen is the far side's terminal: the answers it asked for (where the cursor is, what terminal
 * this is), and 1 while it wants the arrows as ESC O. A terminal of its own does both itself: 0 there. */
int plat_screen_reply(char *out, int max);
int plat_screen_app_keys(void);
/* The text on a row, one byte per cell (0x80 = inverse). Returns the cells, 0 if the screen cannot be read. */
int plat_screen_row(int row, char *out, int max);
/* The Pico's screen shows older lines: pages > 0 half a screen back, < 0 forward, 0 the present. 0 = it cannot now
 * (a full-screen program, or the Mac, whose terminal does this itself). */
int plat_scroll(int pages);

int plat_stat(const char *path, plat_info *out);
int plat_open(const char *path, int mode);          /* handle >= 0, or error */
long plat_read(int h, void *buf, size_t n);         /* bytes, 0 = end, or error */
int plat_file_write(int h, const void *buf, size_t n); /* all of n, or error */
int plat_close(int h);                              /* reports lost writes */
int plat_list(const char *path, plat_list_fn fn, void *ctx);
int plat_remove(const char *path);                  /* file or empty directory */
int plat_mkdir(const char *path);
int plat_rename(const char *from, const char *to);  /* replaces a file atomically */

/* Wi-Fi, as a station. A machine without a radio returns PLAT_ENODEV. */
enum {
    PLAT_WIFI_OFF, PLAT_WIFI_JOINING, PLAT_WIFI_UP, /* up: has an IP address */
    PLAT_WIFI_NONET, PLAT_WIFI_BADAUTH, PLAT_WIFI_FAILED
};
int plat_wifi_join(const char *ssid, const char *pass); /* starts, does not wait; "" = open */
int plat_wifi_state(void);                              /* PLAT_WIFI_*, or PLAT_ENODEV */
void plat_wifi_leave(void);
void plat_wifi_ip(char ip[16]);
/* One echo request. Returns milliseconds and the address, PLAT_ENOENT for an
 * unknown name, PLAT_ETIMEDOUT for no answer. */
int plat_ping(const char *host, char ip[16]);
unsigned plat_millis(void);
size_t plat_ram_free(void); /* the RAM that nothing here uses; only on the Pico */
void plat_sleep(unsigned ms);
/* The RAM that whatever fills the screen borrows while it is open: the editor, the text web or an app, never two at
 * once. What it holds is lost when the next one opens, so clear it first. */
#define PLAT_LENT (128u * 1024u)
void *plat_lent(void);

/* A Bluetooth keyboard; once connected its keys arrive like all others. One is remembered. */
enum {
    PLAT_BT_NONE, PLAT_BT_WAITING, /* none saved; saved but not connected (it connects when a key is pressed) */
    PLAT_BT_LOOKING, PLAT_BT_JOINING, PLAT_BT_CODE, /* code: type it on the keyboard, then Enter */
    PLAT_BT_UP, PLAT_BT_FAILED
};
int plat_bt_state(char *name, size_t n, unsigned long *code); /* PLAT_BT_*, or PLAT_ENODEV */
int plat_bt_now(void);       /* the same state, but never turns the radio on */
int plat_bt_start(int pair); /* 1: look for a new keyboard, 0: connect to the saved one; does not wait */
void plat_bt_stop(void);     /* gives up what plat_bt_start began */
int plat_bt_forget(void);
/* Headphones or a speaker (`bt sound`): NONE, WAITING (paired before), LOOKING, JOINING, UP (just paired), FAILED. */
int plat_bt_sound_state(char *name, size_t n); /* or PLAT_ENODEV; `name`: theirs, "" when there is none */
int plat_bt_sound_pair(void);                  /* starts looking; does not wait */
void plat_bt_sound_stop(void);
int plat_bt_sound_forget(void);
int plat_button(void); /* 1 while the board's white button (BOOTSEL) is held down */

/* One TCP connection, for ssh and the web; share takes it from a listener. */
int plat_tcp_open(const char *host, int port); /* PLAT_ENODEV without a network */
int plat_tcp_send(const void *p, size_t n);    /* all of n, or error */
long plat_tcp_recv(void *p, size_t n, int ms); /* bytes, 0 = none within ms, < 0 closed */
void plat_tcp_close(void);
/* Waits for calls on port (this Mac: on 127.0.0.1, a free port). ip: where to call. The port, or PLAT_ENODEV. */
int plat_tcp_listen(int port, char ip[16]);
/* 1: the next caller that has sent something is the one connection above (the last is closed); 0: none within ms.
 * Callers wait here meanwhile, so one that is silent blocks nobody. */
int plat_tcp_accept(int ms);
void plat_tcp_unlisten(void);
int plat_random(void *p, size_t n);
int plat_poll_byte(void); /* one byte typed, or -1 at once */

/* Plays a video from its https:// link. Starts
 * the video player in place of the OS, so it returns only on failure. */
int plat_video(const char *url);

/* Runs the browser on an address, on words ("?words": always a search) or on "home", its start page.
 * PLAT_OK when it was closed, or an error when it is not installed. */
int plat_browse(const char *what);
/* plat_video for the browser: afterwards the browser opens again on that page, at byte skip and line y. */
int plat_browse_video(const char *url, const char *page, unsigned long skip, long y);

/* The app in flash slot 0 (the player: a program of its own, picoapp.h), 1 (the browser) or 2: those run inside picoos (core.h).
 * 1 and its label, or 0. */
#define PLAT_APPS (APP_SLOTS + 2)
#define APP_PLAYER 0 /* `yt`: the player, or the video app inside picoos, in the same slot */
int plat_app_inside(int slot);                 /* 1: what is there runs inside picoos */
int plat_app_memory(uintptr_t from);           /* the heap ends at `from` from now; 0 = it is already past it */
void *plat_lend(size_t *n);                    /* core.h's lend */
int plat_core1_start(void (*fn)(void), uint32_t *stack, size_t bytes);
void plat_core1_stop(void);
int plat_read_byte(int timeout_ms);
void plat_speed(int fast);
void plat_pixels(const uint8_t *px, size_t n); /* after lcd_window; core.h's pixels */
#define APP_MUSIC (APP_SLOTS + 1) /* `music` with headphones: inside picoos; with none it is the player's */
struct app_label;
int plat_app(int slot, struct app_label *out);
/* Starts it with the typed words, in place of the OS: then it returns only when it cannot. One that runs inside: PLAT_OK when it ends. */
int plat_app_run(int slot, const char *words);

/* Forgets the songs waiting in the player's queue. */
void plat_queue_clear(void);
/* Starts the player on a search: words for YouTube, after \x02 for YouTube Music, after \x03 for pictures; with no words it
 * asks for them. Returns only when it cannot. */
void plat_search(const char *query);

/* One small record (up to 240 bytes) kept across power-off, outside the files,
 * so no command can show it. Saving 0 bytes forgets it. */
int plat_net_save(const void *buf, size_t n);
int plat_net_load(void *buf, size_t n); /* PLAT_OK only for a whole record of n bytes */

/* The whole flash, by offset from its start, for update.c. On the Mac: the file /.flash, if there is one. */
const unsigned char *plat_flash(uint32_t off);
int plat_flash_erase(uint32_t off);                        /* one 4 KB sector; 0: done */
int plat_flash_program(uint32_t off, const uint8_t *page); /* 256 bytes of erased flash; 0: done */
uint32_t plat_flash_spare(void); /* the file slot not in use: a later save may overwrite it */
void plat_restart(void);         /* through stage0 */

#endif
