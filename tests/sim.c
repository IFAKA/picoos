/* The Pico build on the Mac: real shell, console, LCD driver and flash store;
 * the SPI screen and the NOR flash are faked. Keys are read from stdin.
 * The radio is faked: SIM_WIFI=name:password is the one network in range, from
 * SIM_WIFI_FROM ms on. Each key read while idle is one second.
 * SIM_IDLE=[from:]ms: no key comes before then (from then on). SIM_BT=1: a keyboard answers. SIM_BT_SAVED=1: one is remembered.
 * SIM_BUTTON=ms: the white button is held until then. SIM_TIME=seconds: what the time server says once Wi-Fi is up.
 * Usage: picoos-sim FLASHFILE SCREEN.ppm [--cut N]
 * --cut N: power fails during the Nth erase or program (half done), exit 9. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core.h"
#include "console.h"
#include "flashfs.h"
#include "keys.h"
#include "lcd.h"
#include "os.h"
#include "sound.h"

static uint8_t *flash;
static uint8_t screen[LCD_H][LCD_W][2];
static const char *screen_path;
static long ops, cut = -1;
static int x0, x1, y0, y1;

static void die(const char *why)
{
    fprintf(stderr, "sim: %s\n", why);
    exit(3);
}

static void dump(void) /* the screen when the keys ran out */
{
    static int done;
    if (done++)
        return;
    FILE *f = fopen(screen_path, "wb");
    if (!f)
        die("cannot write the screen");
    fprintf(f, "P6\n%d %d\n255\n", LCD_W, LCD_H);
    for (int y = 0; y < LCD_H; y++) {
        for (int x = 0; x < LCD_W; x++) {
            unsigned v = (unsigned)screen[y][x][0] << 8 | screen[y][x][1];
            unsigned char rgb[3] = { (unsigned char)((v >> 11) * 255 / 31),
                                     (unsigned char)((v >> 5 & 63) * 255 / 63),
                                     (unsigned char)((v & 31) * 255 / 31) };
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
}

void lcd_io_reset(void) { memset(screen, 0x5A, sizeof screen); }
void lcd_io_sleep(int ms) { (void)ms; }

void lcd_io_cmd(uint8_t cmd, const uint8_t *d, size_t n)
{
    if (cmd == 0x2A || cmd == 0x2B) {
        if (n != 4)
            die("bad window");
        int a = d[0] << 8 | d[1], b = d[2] << 8 | d[3];
        if (a > b || b >= (cmd == 0x2A ? LCD_W : LCD_H))
            die("window off the screen");
        if (cmd == 0x2A) x0 = a, x1 = b;
        else y0 = a, y1 = b;
    } else if (cmd == 0x2C) {
        if (n != (size_t)(x1 - x0 + 1) * (size_t)(y1 - y0 + 1) * 2)
            die("pixel count does not match the window");
        for (int y = y0; y <= y1; y++, d += (x1 - x0 + 1) * 2)
            memcpy(screen[y][x0], d, (size_t)(x1 - x0 + 1) * 2);
    }
}

const uint8_t *flash_base(void) { return flash; }

/* the whole chip, as update.c sees it: empty, and the sim updates nothing */
const unsigned char *plat_flash(uint32_t off)
{
    static uint8_t chip[0x400000];
    if (!chip[0])
        memset(chip, 0xFF, sizeof chip);
    return chip + off;
}
int plat_flash_erase(uint32_t off) { (void)off; return -1; }
int plat_flash_program(uint32_t off, const uint8_t *page) { (void)off, (void)page; return -1; }
uint32_t plat_flash_spare(void) { return 0x101000u; }
void plat_restart(void) { exit(0); }

/* NOR rules: erase sets a sector to 0xFF, program can only clear bits. */
static void operation(uint32_t off, const uint8_t *page)
{
    uint32_t n = page ? FFS_PAGE : FFS_SECTOR;
    if (off % n || off >= FFS_REGION)
        die("unaligned or out of range flash operation");
    int fail = ++ops == cut;
    if (fail)
        n /= 2;
    for (uint32_t i = 0; i < n; i++) {
        if (page && flash[off + i] != 0xFF && page[i] != 0xFF)
            die("program over data that was not erased");
        flash[off + i] = page ? (uint8_t)(flash[off + i] & page[i]) : 0xFF;
    }
    if (fail)
        _exit(9);
}

int flash_erase(uint32_t off) { operation(off, NULL); return 0; }
int flash_program(uint32_t off, const uint8_t *page) { operation(off, page); return 0; }

static unsigned now_ms;
static int wifi = PLAT_WIFI_OFF;

int plat_wifi_join(const char *ssid, const char *pass)
{
    const char *net = getenv("SIM_WIFI"), *from = getenv("SIM_WIFI_FROM");
    size_t n = strlen(ssid);
    if (!net || strncmp(net, ssid, n) || net[n] != ':' || (from && now_ms < (unsigned)atol(from)))
        wifi = PLAT_WIFI_NONET;
    else
        wifi = strcmp(net + n + 1, pass) ? PLAT_WIFI_BADAUTH : PLAT_WIFI_UP;
    return PLAT_OK;
}

int plat_wifi_state(void) { return wifi; }
void plat_wifi_leave(void) { wifi = PLAT_WIFI_OFF; }

/* SIM_BT=1: a keyboard answers; each look at the state moves one step on. */
static int bt = PLAT_BT_NONE;
static int bt_saved(void) { return getenv("SIM_BT_SAVED") ? PLAT_BT_WAITING : PLAT_BT_NONE; }
int plat_bt_state(char *name, size_t n, unsigned long *code)
{
    int is = bt;
    snprintf(name, n, "Fake Keyboard");
    *code = 1234;
    if (getenv("SIM_BT") && bt >= PLAT_BT_LOOKING && bt < PLAT_BT_UP)
        bt++;
    return is;
}
int plat_bt_now(void) { return bt; }
int plat_bt_start(int pair) { bt = pair ? PLAT_BT_LOOKING : PLAT_BT_JOINING; return PLAT_OK; }
void plat_bt_stop(void) { bt = bt_saved(); }
int plat_bt_forget(void) { bt = PLAT_BT_NONE; return PLAT_OK; }

/* SIM_BT_SOUND=1: headphones answer `bt sound`, one step per look; SIM_BT_SOUND_SAVED=1: some are remembered. */
static int sound = PLAT_BT_NONE;
int plat_bt_sound_state(char *name, size_t n)
{
    int is = sound;
    if (is == PLAT_BT_NONE && getenv("SIM_BT_SOUND_SAVED"))
        is = PLAT_BT_WAITING;
    snprintf(name, n, "%s", is == PLAT_BT_NONE ? "" : "Fake Buds");
    if (getenv("SIM_BT_SOUND") && sound >= PLAT_BT_LOOKING && sound < PLAT_BT_UP)
        sound = sound == PLAT_BT_LOOKING ? PLAT_BT_JOINING : PLAT_BT_UP;
    return is;
}
int plat_bt_sound_pair(void) { sound = PLAT_BT_LOOKING; return PLAT_OK; }
void plat_bt_sound_stop(void) { sound = PLAT_BT_NONE; }
int plat_bt_sound_forget(void) { sound = PLAT_BT_NONE; unsetenv("SIM_BT_SOUND_SAVED"); return PLAT_OK; }

/* sound.h: no headphones on the Mac. */
void sound_start(void *mem, int size) { (void)mem; (void)size; }
int sound_state(void) { return SOUND_NONE; }
const char *sound_name(void) { return ""; }
void sound_play(int on) { (void)on; }
void sound_drop(void) {}
uint32_t sound_played(void) { return 0; }
void sound_poll(void) {}
void sound_volume(int percent) { (void)percent; }
void sound_stop(void) {}
void sound_rest(void) {}
int sound_room(void) { return 0; }
void sound_write(const int16_t *lr, int n) { (void)lr; (void)n; }

int plat_app_inside(int slot) { (void)slot; return 0; }
int plat_app_memory(uintptr_t from) { (void)from; return 1; }
void *plat_lend(size_t *n) { *n = 0; return NULL; }
int plat_core1_start(void (*fn)(void), uint32_t *stack, size_t bytes) { (void)fn; (void)stack; (void)bytes; return 0; }
void plat_core1_stop(void) {}
int plat_read_byte(int timeout_ms) { (void)timeout_ms; return -1; }
void plat_speed(int fast) { (void)fast; }
void plat_pixels(const uint8_t *px, size_t n) { (void)px; (void)n; }

int plat_tcp_open(const char *host, int port) { (void)host; (void)port; return PLAT_ENODEV; }
int plat_tcp_send(const void *p, size_t n) { (void)p; (void)n; return PLAT_EIO; }
long plat_tcp_recv(void *p, size_t n, int ms) { (void)p; (void)n; (void)ms; return -1; }
void plat_tcp_close(void) {}
int plat_tcp_listen(int port, char ip[16]) { (void)port; ip[0] = '\0'; return PLAT_ENODEV; }
int plat_tcp_accept(int ms) { (void)ms; return 0; }
void plat_tcp_unlisten(void) {}
int plat_random(void *p, size_t n) { memset(p, 7, n); return PLAT_OK; }
int plat_poll_byte(void) { return -1; }
/* SIM_APP=1: slot 1 holds an app named `hello`; starting it prints the words and ends the run. */
extern const struct guest app_head; /* apps/hello: the app that runs inside, there with SIM_GUEST=1 */
size_t plat_ram_free(void) { return 0; }
void *plat_lent(void) { static _Alignas(16) char ram[PLAT_LENT]; return ram; }
int plat_app(int slot, struct app_label *out)
{
    if (slot == APP_SLOTS) {
        if (getenv("SIM_GUEST"))
            *out = app_head.label;
        return getenv("SIM_GUEST") != NULL;
    }
    if (slot == APP_MUSIC) { /* SIM_MUSIC=1: `music` is in its slot */
        static const struct app_label music = { APP_MAGIC, "music", "songs on the headphones" };
        if (getenv("SIM_MUSIC"))
            *out = music;
        return getenv("SIM_MUSIC") != NULL;
    }
    static _Alignas(4) char flash_slot[256];
    static const struct app_label label = { APP_MAGIC, "hello", "example app" };
    memcpy(flash_slot + 64, &label, sizeof label);
    const struct app_label *l = slot == 1 && getenv("SIM_APP") ? app_label_in(flash_slot, sizeof flash_slot) : NULL;
    if (l)
        *out = *l;
    return l != NULL;
}
int plat_app_run(int slot, const char *words)
{
    if (slot == APP_SLOTS)
        return core_run(&app_head, words);
    printf("[app %d: %s]\n", slot, words);
    dump();
    exit(0);
}
int plat_browse_video(const char *url, const char *page, unsigned long skip, long y)
{
    (void)url; (void)page; (void)skip; (void)y;
    return PLAT_ENODEV;
}
int plat_browse(const char *what)
{
    (void)what;
    return PLAT_ENODEV;
}

int plat_video(const char *url)
{
    (void)url;
    return PLAT_ENODEV;
}
void plat_queue_clear(void) { }
void plat_search(const char *query) { (void)query; }
void plat_wifi_ip(char ip[16]) { strcpy(ip, "10.0.0.7"); }
unsigned plat_millis(void) { return now_ms; }
void plat_sleep(unsigned ms) { now_ms += ms; }

int plat_ping(const char *host, char ip[16])
{
    ip[0] = '\0';
    if (!strcmp(host, "nowhere"))
        return PLAT_ENOENT;
    strcpy(ip, "10.0.0.1");
    return strcmp(host, "mac") ? PLAT_ETIMEDOUT : 3;
}

static int read_byte(int timeout_ms)
{
    unsigned char c;
    if (timeout_ms < 0) {
        now_ms += 1000;
        net_tick();
    }
    if (getenv("SIM_MARK_KEYS") && write(1, "<key>", 5) != 5) /* what stands before it was sent before the key */
        die("stdout");
    if (read(0, &c, 1) == 1)
        return c;
    dump();
    return -1;
}

int plat_key_ready(int ms)
{
    const char *idle = getenv("SIM_IDLE");
    const char *to = idle ? strchr(idle, ':') : NULL;
    if (!idle || (to && now_ms < (unsigned)atol(idle)) || now_ms >= (unsigned)atol(to ? to + 1 : idle))
        return 1;
    now_ms += (unsigned)ms;
    net_tick();
    return 0;
}
int plat_button(void)
{
    const char *held = getenv("SIM_BUTTON");
    return held && now_ms < (unsigned)atol(held);
}
static long long time_base;
long long plat_time(void) { return time_base + now_ms / 1000; }
void plat_time_set(long long t) { time_base = t - now_ms / 1000; }
long long plat_net_time(void)
{
    static int told;
    const char *utc = getenv("SIM_TIME");
    return utc && wifi == PLAT_WIFI_UP && !told++ ? atoll(utc) : 0;
}
int plat_screen_row(int row, char *out, int max) { return console_row(row, out, max); }
int plat_screen_reply(char *out, int max) { return console_reply(out, max); }
int plat_screen_app_keys(void) { return console_app_keys(); }

void plat_banner(const char *text) { console_banner(text); }
void plat_status(const char *text) { console_status(text); }
int plat_brightness(int percent) { (void)percent; return PLAT_OK; }
int plat_read_key(void) { return keys_read(read_byte); }
void plat_write(const char *s, size_t n)
{
    console_write(s, n);
    if (write(1, s, n) != (ssize_t)n)
        die("stdout");
}
void plat_screen_size(int *rows, int *cols) { *rows = CON_ROWS; *cols = CON_COLS; }

/* picoos-sim --term: the console alone, as ssh uses it. Out: the answers it gave, the arrows' mode, then the cells. */
static int terminal(void)
{
    console_init();
    char in[64], out[64], row[CON_COLS];
    ssize_t n;
    while ((n = read(0, in, sizeof in)) > 0) {
        console_write(in, (size_t)n);
        fwrite(out, 1, (size_t)console_reply(out, sizeof out), stdout);
    }
    printf("\n%d\n", console_app_keys());
    for (int r = 0; r < CON_ROWS; r++)
        fwrite(row, 1, (size_t)console_row(r, row, CON_COLS), stdout);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--term"))
        return terminal();
    if (argc != 3 && !(argc == 5 && !strcmp(argv[3], "--cut")))
        die("usage: picoos-sim FLASHFILE SCREEN.ppm [--cut N]");
    int fd = open(argv[1], O_RDWR | O_CREAT, 0644);
    struct stat st;
    if (fd < 0 || fstat(fd, &st))
        die("cannot open the flash file");
    int fresh = st.st_size != FFS_REGION;
    if (fresh && ftruncate(fd, FFS_REGION))
        die("cannot size the flash file");
    flash = mmap(NULL, FFS_REGION, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (flash == MAP_FAILED)
        die("mmap");
    if (fresh)
        memset(flash, 0xFF, FFS_REGION);
    screen_path = argv[2];
    if (argc == 5)
        cut = atol(argv[4]);
    console_init();
    flashfs_mount();
    bt = bt_saved();
    net_boot();
    shell_run();
    dump();
    fprintf(stderr, "ops %ld\n", ops);
    return 0;
}

