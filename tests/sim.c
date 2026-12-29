/* The Pico build on the Mac: real shell, console, LCD driver and flash store;
 * the SPI screen and the NOR flash are faked. Keys are read from stdin.
 * The radio is faked: SIM_WIFI=name:password is the one network in range, from
 * SIM_WIFI_FROM ms on. Each key read while idle is one second.
 * SIM_IDLE=[from:]ms: no key comes before then (from then on). SIM_BT=1: a keyboard answers. SIM_BT_SAVED=1: one is remembered.
 * SIM_BUTTON=ms: the white button is held until then. SIM_TIME=seconds: what the time server says once Wi-Fi is up.
 * Usage: picoos-sim FLASHFILE SCREEN.ppm [--cut N]
 * --cut N: power fails during the Nth erase or program (half done), exit 9.
 * Built with -DSIM_NET (tests/e2e.py): keys arrive when they are typed, TCP goes to this Mac only, and SIGUSR1 writes
 * the screen to $SIM_SHOTS.ppm and its text to $SIM_SHOTS.txt. */
#include <fcntl.h>
#ifdef SIM_NET
#include <arpa/inet.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#endif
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
short *tts(const char *text, short *out);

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

#ifdef SIM_NET
/* test code: the driver only asks when the screen is quiet */
static void shot(int sig)
{
    (void)sig;
    const char *to = getenv("SIM_SHOTS");
    char name[1024], done_name[1024], row[CON_COLS];
    if (!to)
        return;
    snprintf(name, sizeof name, "%s.tmp", to);
    FILE *f = fopen(name, "wb");
    fprintf(f, "P6\n%d %d\n255\n", LCD_W, LCD_H);
    for (int y = 0; y < LCD_H; y++)
        for (int x = 0; x < LCD_W; x++) {
            unsigned v = (unsigned)screen[y][x][0] << 8 | screen[y][x][1];
            unsigned char rgb[3] = { (unsigned char)((v >> 11) * 255 / 31), (unsigned char)((v >> 5 & 63) * 255 / 63),
                                     (unsigned char)((v & 31) * 255 / 31) };
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
    snprintf(done_name, sizeof done_name, "%s.ppm", to);
    rename(name, done_name);
    f = fopen(name, "wb");
    for (int r = 0; r < CON_ROWS; r++) {
        fwrite(row, 1, (size_t)console_row(r, row, CON_COLS), f); /* a code may be '\n': no separators */
    }
    fclose(f);
    snprintf(done_name, sizeof done_name, "%s.txt", to);
    rename(name, done_name);
}
#endif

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
int plat_wifi_power_save(int on) { (void)on; return PLAT_OK; }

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
int sound_room(void) { return 0; }
void sound_write(const int16_t *lr, int n) { (void)lr; (void)n; }
int sound_aac(const uint8_t *au, int n) { (void)au; (void)n; return 0; }
/* SIM_SAY=file: a computer is on the cable; what goes to it only lands there */
int plat_usb_write(const char *s, size_t n)
{
    FILE *f = getenv("SIM_SAY") ? fopen(getenv("SIM_SAY"), "ab") : NULL;
    if (!f)
        return 0;
    fwrite(s, 1, n, f);
    fclose(f);
    return 1;
}
int plat_bt_sound_aac(int on) { (void)on; return PLAT_OK; }

int plat_app_memory(uintptr_t from) { (void)from; return 1; }
size_t plat_heap_most(size_t *room) { *room = 0; return 0; }
void *plat_lend(size_t *n) { *n = 0; return NULL; }
int plat_core1_start(void (*fn)(void), uint32_t *stack, size_t bytes) { (void)fn; (void)stack; (void)bytes; return 0; }
void plat_core1_stop(void) {}
int plat_read_byte(int timeout_ms) { (void)timeout_ms; return -1; }
void plat_speed(int fast) { (void)fast; }
void plat_pixels(const uint8_t *px, size_t n) { (void)px; (void)n; }

#ifdef SIM_NET
unsigned plat_millis(void);
/* As plat_pico.c answers, but only this Mac can be reached: every other name is unknown, as with no DNS. */
static int tcp = -1, listener = -1;

int plat_tcp_open(const char *host, int port)
{
    if (wifi != PLAT_WIFI_UP)
        return PLAT_ENODEV;
    plat_tcp_close();
    if (strcmp(host, "127.0.0.1") && strcmp(host, "localhost"))
        return PLAT_ENOENT;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    tcp = socket(AF_INET, SOCK_STREAM, 0);
    if (tcp < 0 || connect(tcp, (struct sockaddr *)&a, sizeof a)) {
        plat_tcp_close();
        return PLAT_ETIMEDOUT;
    }
    return PLAT_OK;
}

int plat_tcp_send(const void *p, size_t n) { return tcp >= 0 && send(tcp, p, n, 0) == (ssize_t)n ? PLAT_OK : PLAT_EIO; }

/* a signal (the screen picture) must not end a wait */
static int wait_for(int fd, int ms)
{
    struct pollfd f = { .fd = fd, .events = POLLIN };
    unsigned from = plat_millis();
    for (;;) {
        int left = ms < 0 ? -1 : ms - (int)(plat_millis() - from);
        int r = poll(&f, 1, ms < 0 || left > 0 ? left : 0);
        if (r >= 0)
            return r > 0;
    }
}

long plat_tcp_recv(void *p, size_t n, int ms)
{
    if (tcp < 0)
        return -1;
    if (!wait_for(tcp, ms))
        return 0;
    ssize_t got = recv(tcp, p, n, 0);
    return got > 0 ? (long)got : -1;
}

void plat_tcp_close(void)
{
    if (tcp >= 0)
        close(tcp);
    tcp = -1;
}

int plat_tcp_listen(int port, char ip[16])
{
    struct sockaddr_in a = { .sin_family = AF_INET };
    socklen_t len = sizeof a;
    (void)port; /* a free one */
    ip[0] = '\0';
    if (wifi != PLAT_WIFI_UP)
        return PLAT_ENODEV;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0 || bind(listener, (struct sockaddr *)&a, sizeof a) || listen(listener, 4) ||
        getsockname(listener, (struct sockaddr *)&a, &len))
        return PLAT_EIO;
    strcpy(ip, "127.0.0.1");
    return ntohs(a.sin_port);
}

int plat_tcp_accept(int ms)
{
    plat_tcp_close();
    if (!wait_for(listener, ms))
        return 0;
    tcp = accept(listener, NULL, NULL);
    return tcp >= 0;
}

void plat_tcp_unlisten(void)
{
    if (listener >= 0)
        close(listener);
    listener = -1;
}

int plat_random(void *p, size_t n) { arc4random_buf(p, n); return PLAT_OK; }
int plat_poll_byte(void)
{
    unsigned char c;
    return wait_for(0, 0) && read(0, &c, 1) == 1 ? c : -1;
}
#else
int plat_tcp_open(const char *host, int port) { (void)host; (void)port; return PLAT_ENODEV; }
int plat_tcp_send(const void *p, size_t n) { (void)p; (void)n; return PLAT_EIO; }
long plat_tcp_recv(void *p, size_t n, int ms) { (void)p; (void)n; (void)ms; return -1; }
void plat_tcp_close(void) {}
int plat_tcp_listen(int port, char ip[16]) { (void)port; ip[0] = '\0'; return PLAT_ENODEV; }
int plat_tcp_accept(int ms) { (void)ms; return 0; }
void plat_tcp_unlisten(void) {}
int plat_random(void *p, size_t n) { memset(p, 7, n); return PLAT_OK; }
int plat_poll_byte(void) { return -1; }
#endif
/* SIM_APP=1: slot 1 holds an app named `hello`; starting any that is not apps/hello prints the words and ends the run. */
extern const struct guest app_head; /* apps/hello: the app that runs inside, there with SIM_GUEST=1 */
size_t plat_ram_free(void) { return 0; }
void *plat_lent(void) { static _Alignas(16) char ram[PLAT_LENT]; return ram; }
int plat_app(int slot, struct app_label *out)
{
    static const struct app_label label = { APP_MAGIC, "hello", "example app" };
    if (slot == APP_GUEST && getenv("SIM_GUEST"))
        *out = app_head.label;
    else if (slot == APP_BROWSER && getenv("SIM_APP"))
        *out = label;
    else
        return 0;
    return 1;
}
int plat_app_run(int slot, const char *words)
{
    if (slot == APP_GUEST)
        return core_run(&app_head, words);
    if (!getenv("SIM_APP") && !getenv("SIM_WIFI"))
        return PLAT_ENOENT; /* an empty slot */
    printf("[app %d: %s]\n", slot, words);
    dump();
    exit(0);
}
int plat_browse(const char *what)
{
    (void)what;
    return PLAT_ENODEV;
}

void plat_wifi_ip(char ip[16]) { strcpy(ip, "10.0.0.7"); }
#ifdef SIM_NET
/* real time on top of the pretend one, so that network time limits end */
unsigned plat_millis(void)
{
    static struct timeval first;
    struct timeval t;
    gettimeofday(&t, NULL);
    if (!first.tv_sec)
        first = t;
    return now_ms + (unsigned)((t.tv_sec - first.tv_sec) * 1000 + (t.tv_usec - first.tv_usec) / 1000);
}
#else
unsigned plat_millis(void) { return now_ms; }
#endif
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
#ifdef SIM_NET
    if (timeout_ms < 0) {
        while (!wait_for(0, 100))
            net_tick();
    } else if (!wait_for(0, timeout_ms)) {
        return -1;
    }
    if (read(0, &c, 1) == 1)
        return c;
    dump();
    exit(0);
#endif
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
#ifdef SIM_NET
    if (wait_for(0, ms))
        return 1;
    net_tick();
    return 0;
#endif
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
long long plat_time(void) { return time_base + plat_millis() / 1000; }
void plat_time_set(long long t) { time_base = t - plat_millis() / 1000; }
long long plat_net_time(void)
{
    static int told;
    const char *utc = getenv("SIM_TIME");
    return utc && wifi == PLAT_WIFI_UP && !told++ ? atoll(utc) : 0;
}
int plat_screen_row(int row, char *out, int max) { return console_row(row, out, max); }
int plat_scroll(int pages) { return console_scroll(pages); }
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
    if (argc == 3 && !strcmp(argv[1], "--tts")) { /* what `say` must give: tts() of it all at once */
        static short out[1 << 20];
        fwrite(out, 2, (size_t)(tts(argv[2], out) - out), stdout);
        return 0;
    }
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
#ifdef SIM_NET
    struct sigaction act = { .sa_handler = shot, .sa_flags = SA_RESTART };
    sigaction(SIGUSR1, &act, NULL);
    signal(SIGPIPE, SIG_IGN);
#endif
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

