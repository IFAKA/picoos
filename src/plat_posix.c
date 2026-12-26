/* The only file allowed to include POSIX headers. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "keys.h"
#include "plat.h"

static int root_fd = -1;
static struct termios saved_tty;
static volatile sig_atomic_t tty_raw;

static int map_errno(void)
{
    switch (errno) {
    case ENOENT: return PLAT_ENOENT;
    case EEXIST: return PLAT_EEXIST;
    case ENOTDIR: return PLAT_ENOTDIR;
    case EISDIR: return PLAT_EISDIR;
    case ENOTEMPTY: return PLAT_ENOTEMPTY;
    case EACCES: case EPERM: case EROFS: return PLAT_EACCES;
    case ENOSPC: case EDQUOT: case EFBIG: return PLAT_ENOSPC;
    case ENAMETOOLONG: return PLAT_ENAMETOOLONG;
    case ELOOP: return PLAT_ELINK;
    case EINVAL: return PLAT_EINVAL;
    default: return PLAT_EIO;
    }
}

static void restore_tty(void)
{
    if (tty_raw) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved_tty);
        tty_raw = 0;
    }
}

static void on_signal(int sig)
{
    restore_tty();
    signal(sig, SIG_DFL);
    raise(sig);
}

int plat_init(const char *root)
{
    if (mkdir(root, 0755) != 0 && errno != EEXIST)
        return map_errno();
    root_fd = open(root, O_RDONLY | O_DIRECTORY);
    if (root_fd < 0)
        return map_errno();
    signal(SIGXFSZ, SIG_IGN); /* a too-big write must fail, not kill us */
    signal(SIGPIPE, SIG_IGN);
    if (tcgetattr(STDIN_FILENO, &saved_tty) == 0) {
        struct termios t = saved_tty;
        t.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR | ISTRIP);
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        /* TCSADRAIN keeps keys typed before we started */
        if (tcsetattr(STDIN_FILENO, TCSADRAIN, &t) == 0)
            tty_raw = 1;
        signal(SIGTERM, on_signal);
        signal(SIGHUP, on_signal);
    }
    return PLAT_OK;
}

void plat_shutdown(void)
{
    restore_tty();
    if (root_fd >= 0)
        close(root_fd);
    root_fd = -1;
}

/* timeout_ms < 0 blocks. Returns the byte or -1. */
static int read_byte(int timeout_ms)
{
    unsigned char c;
    for (;;) {
        if (timeout_ms >= 0) {
            struct pollfd p = { STDIN_FILENO, POLLIN, 0 };
            if (poll(&p, 1, timeout_ms) <= 0)
                return -1;
        }
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if (n == 1)
            return c;
        if (n < 0 && errno == EINTR)
            continue;
        return -1;
    }
}

int plat_read_key(void)
{
    return keys_read(read_byte);
}

void plat_write(const char *s, size_t n)
{
    while (n > 0) {
        ssize_t w = write(STDOUT_FILENO, s, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return;
        s += w;
        n -= (size_t)w;
    }
}

int plat_key_ready(int ms)
{
    struct pollfd p = { STDIN_FILENO, POLLIN, 0 };
    return poll(&p, 1, ms) > 0;
}

static long long time_shift; /* what `date` changed: the Mac's clock stays */

long long plat_time(void)
{
    time_t now = time(NULL);
    struct tm local;
    localtime_r(&now, &local);
    return (long long)now + local.tm_gmtoff + time_shift;
}

void plat_time_set(long long t) { time_shift += t - plat_time(); }
long long plat_net_time(void) { return 0; } /* the Mac's clock is right */

void plat_status(const char *text) { (void)text; }

void plat_banner(const char *text)
{
    if (!text)
        return;
    plat_write("\x1b" "7\x1b[1;1H\x1b[7m", 12);
    plat_write(text, strlen(text));
    plat_write("\x1b[0m\x1b" "8\a", 7);
}

int plat_brightness(int percent) { (void)percent; return PLAT_ENODEV; }

/* the terminal owns the screen: no hints here */
int plat_screen_reply(char *out, int max) { (void)out; (void)max; return 0; } /* the real terminal answers */
int plat_screen_app_keys(void) { return 0; }
int plat_scroll(int pages) { (void)pages; return 0; } /* so does scrolling back */

int plat_screen_row(int row, char *out, int max)
{
    (void)row, (void)out, (void)max;
    return 0;
}

void plat_screen_size(int *rows, int *cols)
{
    struct winsize w;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_row && w.ws_col) {
        *rows = w.ws_row;
        *cols = w.ws_col;
    } else {
        *rows = 24;
        *cols = 80;
    }
}

/* Opens the parent directory of path one part at a time, refusing symlinks,
 * so no operation can be redirected outside the root. *leaf is the last part
 * ("." for "/"). Returns a descriptor the caller closes, or an error. */
static int open_parent(const char *path, const char **leaf)
{
    int fd = dup(root_fd);
    if (fd < 0)
        return map_errno();
    const char *p = path;
    while (*p == '/')
        p++;
    for (;;) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if ((len == 2 && p[0] == '.' && p[1] == '.')) {
            close(fd);
            return PLAT_EINVAL;
        }
        if (!slash)
            break;
        char part[256];
        if (len >= sizeof part) {
            close(fd);
            return PLAT_ENAMETOOLONG;
        }
        memcpy(part, p, len);
        part[len] = '\0';
        int next = openat(fd, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        int err = next < 0 ? map_errno() : PLAT_OK;
        if (err == PLAT_ENOTDIR) { /* macOS reports a symlink this way */
            struct stat st;
            if (fstatat(fd, part, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(st.st_mode))
                err = PLAT_ELINK;
        }
        close(fd);
        if (next < 0)
            return err;
        fd = next;
        p = slash + 1;
    }
    *leaf = *p ? p : ".";
    return fd;
}

static void fill_info(const struct stat *st, plat_info *out)
{
    out->type = S_ISDIR(st->st_mode) ? PLAT_DIR
              : S_ISREG(st->st_mode) ? PLAT_FILE : PLAT_OTHER;
    out->size = (long)st->st_size;
}

int plat_stat(const char *path, plat_info *out)
{
    const char *leaf;
    int dir = open_parent(path, &leaf);
    if (dir < 0)
        return dir;
    struct stat st;
    int r = PLAT_OK;
    if (fstatat(dir, leaf, &st, AT_SYMLINK_NOFOLLOW) != 0)
        r = map_errno();
    else if (S_ISLNK(st.st_mode))
        r = PLAT_ELINK;
    else
        fill_info(&st, out);
    close(dir);
    return r;
}

int plat_open(const char *path, int mode)
{
    const char *leaf;
    int dir = open_parent(path, &leaf);
    if (dir < 0)
        return dir;
    int flags = O_NOFOLLOW | O_NONBLOCK;
    flags |= mode == PLAT_CREATE_NEW ? O_WRONLY | O_CREAT | O_EXCL : O_RDONLY;
    int fd = openat(dir, leaf, flags, 0644);
    int r = fd < 0 ? map_errno() : fd;
    close(dir);
    if (fd >= 0) {
        struct stat st;
        int err = fstat(fd, &st) != 0 ? map_errno() : PLAT_OK;
        if (err == PLAT_OK && !S_ISREG(st.st_mode))
            err = S_ISDIR(st.st_mode) ? PLAT_EISDIR : PLAT_EINVAL;
        if (err != PLAT_OK) {
            r = err;
            close(fd);
        }
    }
    return r;
}

long plat_read(int h, void *buf, size_t n)
{
    for (;;) {
        ssize_t r = read(h, buf, n);
        if (r >= 0)
            return (long)r;
        if (errno != EINTR)
            return map_errno();
    }
}

int plat_file_write(int h, const void *buf, size_t n)
{
    const char *p = buf;
    while (n > 0) {
        ssize_t w = write(h, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w < 0)
            return map_errno();
        if (w == 0)
            return PLAT_ENOSPC;
        p += w;
        n -= (size_t)w;
    }
    return PLAT_OK;
}

int plat_close(int h)
{
    int r = PLAT_OK;
    int flags = fcntl(h, F_GETFL);
    if (flags >= 0 && (flags & O_ACCMODE) != O_RDONLY && fsync(h) != 0)
        r = map_errno();
    if (close(h) != 0 && r == PLAT_OK)
        r = map_errno();
    return r;
}

int plat_list(const char *path, plat_list_fn fn, void *ctx)
{
    const char *leaf;
    int dir = open_parent(path, &leaf);
    if (dir < 0)
        return dir;
    int fd = openat(dir, leaf, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    int err = fd < 0 ? map_errno() : PLAT_OK;
    close(dir);
    if (fd < 0)
        return err;
    DIR *d = fdopendir(fd);
    if (!d) {
        err = map_errno();
        close(fd);
        return err;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        struct stat st;
        plat_info info = { PLAT_OTHER, 0 };
        if (fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0)
            fill_info(&st, &info);
        fn(e->d_name, &info, ctx);
    }
    closedir(d);
    return PLAT_OK;
}

int plat_remove(const char *path)
{
    const char *leaf;
    int dir = open_parent(path, &leaf);
    if (dir < 0)
        return dir;
    struct stat st;
    int r = PLAT_OK;
    if (fstatat(dir, leaf, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
        unlinkat(dir, leaf, S_ISDIR(st.st_mode) ? AT_REMOVEDIR : 0) != 0)
        r = map_errno();
    close(dir);
    return r;
}

int plat_mkdir(const char *path)
{
    const char *leaf;
    int dir = open_parent(path, &leaf);
    if (dir < 0)
        return dir;
    int r = mkdirat(dir, leaf, 0755) != 0 ? map_errno() : PLAT_OK;
    close(dir);
    return r;
}

int plat_rename(const char *from, const char *to)
{
    const char *from_leaf, *to_leaf;
    int a = open_parent(from, &from_leaf);
    if (a < 0)
        return a;
    int b = open_parent(to, &to_leaf);
    if (b < 0) {
        close(a);
        return b;
    }
    int r = PLAT_OK;
    struct stat old, src;
    if (fstatat(b, to_leaf, &old, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(old.st_mode)) {
        /* replacing a file: honour read-only, keep its permissions */
        if (!(old.st_mode & S_IWUSR))
            r = PLAT_EACCES;
        else if (fstatat(a, from_leaf, &src, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(src.st_mode))
            fchmodat(a, from_leaf, old.st_mode & 0777, 0);
    }
    if (r == PLAT_OK && renameat(a, from_leaf, b, to_leaf) != 0)
        r = map_errno();
    close(a);
    close(b);
    return r;
}

/* ---- no radio on the host build ---- */

int plat_wifi_join(const char *ssid, const char *pass) { (void)ssid; (void)pass; return PLAT_ENODEV; }
int plat_wifi_state(void) { return PLAT_ENODEV; }
int plat_bt_state(char *name, size_t n, unsigned long *code) { (void)name; (void)n; (void)code; return PLAT_ENODEV; }
int plat_bt_now(void) { return PLAT_ENODEV; }
int plat_bt_start(int pair) { (void)pair; return PLAT_ENODEV; }
void plat_bt_stop(void) {}
int plat_bt_forget(void) { return PLAT_ENODEV; }
int plat_bt_sound_state(char *name, size_t n) { (void)name; (void)n; return PLAT_ENODEV; }
int plat_bt_sound_pair(void) { return PLAT_ENODEV; }
void plat_bt_sound_stop(void) {}
int plat_bt_sound_forget(void) { return PLAT_ENODEV; }
int plat_button(void) { return 0; }

/* The Mac's microphone stays off: tests give files, PICOOS_MIC (16 kHz, 16 bit) and PICOOS_NET. */
static FILE *mic_file;
int plat_mic_start(void *mem, size_t n)
{
    const char *path = getenv("PICOOS_MIC");
    (void)mem;
    (void)n;
    mic_file = path ? fopen(path, "rb") : NULL;
    return mic_file ? PLAT_OK : PLAT_ENODEV;
}
int plat_mic_state(void) { return mic_file ? PLAT_MIC_ON : PLAT_MIC_OFF; }
int plat_mic_read(int16_t *s, int n)
{
    int got = (int)fread(s, 2, (size_t)n, mic_file);
    if (!got) { /* then it is quiet */
        memset(s, 0, (size_t)n * 2);
        got = n;
    }
    return got;
}
void plat_mic_stop(void)
{
    fclose(mic_file);
    mic_file = NULL;
}
const uint8_t *plat_voice_net(void)
{
    static uint8_t net[128 * 1024];
    const char *path = getenv("PICOOS_NET");
    FILE *f = path ? fopen(path, "rb") : NULL;
    size_t n = f ? fread(net, 1, sizeof net, f) : 0;
    if (f)
        fclose(f);
    return n ? net : NULL;
}
int plat_app(int slot, struct app_label *out) { (void)slot; (void)out; return 0; }
int plat_app_memory(uintptr_t from) { (void)from; return 1; }
size_t plat_heap_most(size_t *room) { *room = 0; return 0; }
void *plat_lend(size_t *n) { *n = 0; return NULL; }
int plat_core1_start(void (*fn)(void), uint32_t *stack, size_t bytes) { (void)fn; (void)stack; (void)bytes; return 0; }
void plat_core1_stop(void) {}
int plat_read_byte(int timeout_ms) { (void)timeout_ms; return -1; }
void plat_speed(int fast) { (void)fast; }
void plat_pixels(const uint8_t *px, size_t n) { (void)px; (void)n; }

int plat_app_run(int slot, const char *words) { (void)slot; (void)words; return PLAT_ENODEV; }
int plat_browse(const char *what)
{
    (void)what;
    return PLAT_ENODEV;
}


void plat_wifi_leave(void) {}
void plat_wifi_ip(char ip[16]) { ip[0] = '\0'; }
int plat_ping(const char *host, char ip[16]) { (void)host; ip[0] = '\0'; return PLAT_ENODEV; }
unsigned plat_millis(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned)((unsigned long long)t.tv_sec * 1000u + (unsigned long long)t.tv_nsec / 1000000u);
}
void plat_sleep(unsigned ms) { (void)ms; }
int plat_net_save(const void *buf, size_t n) { (void)buf; (void)n; return PLAT_ENODEV; }
int plat_net_load(void *buf, size_t n) { (void)buf; (void)n; return PLAT_ENODEV; }

static int tcp = -1;

int plat_tcp_open(const char *host, int port)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *found;
    char service[8];
    snprintf(service, sizeof service, "%d", port);
    if (getaddrinfo(host, service, &hints, &found))
        return PLAT_ENOENT;
    tcp = socket(AF_INET, SOCK_STREAM, 0);
    int bad = tcp < 0 || connect(tcp, found->ai_addr, found->ai_addrlen);
    freeaddrinfo(found);
    if (bad)
        plat_tcp_close();
    return bad ? PLAT_ETIMEDOUT : PLAT_OK;
}

int plat_tcp_send(const void *p, size_t n)
{
    const char *at = p;
    while (n > 0) {
        ssize_t w = send(tcp, at, n, 0);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return PLAT_EIO;
        at += w;
        n -= (size_t)w;
    }
    return PLAT_OK;
}

long plat_tcp_recv(void *p, size_t n, int ms)
{
    struct pollfd f = { .fd = tcp, .events = POLLIN };
    if (poll(&f, 1, ms) <= 0)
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

enum { WAITING = 4 };
static int listener = -1, waiting[WAITING], waits; /* oldest first */

static int take_waiting(int i)
{
    int fd = waiting[i];
    memmove(waiting + i, waiting + i + 1, (size_t)(--waits - i) * sizeof *waiting);
    return fd;
}

int plat_tcp_listen(int port, char ip[16])
{
    struct sockaddr_in a = { .sin_family = AF_INET };
    socklen_t len = sizeof a;
    (void)port; /* this Mac: a free one, and only for itself */
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0 || bind(listener, (struct sockaddr *)&a, sizeof a) || listen(listener, WAITING) ||
        getsockname(listener, (struct sockaddr *)&a, &len)) {
        plat_tcp_unlisten();
        return PLAT_EIO;
    }
    strcpy(ip, "127.0.0.1");
    return ntohs(a.sin_port);
}

int plat_tcp_accept(int ms)
{
    plat_tcp_close();
    for (unsigned from = plat_millis();;) {
        struct pollfd f[1 + WAITING] = { { .fd = listener, .events = POLLIN } };
        for (int i = 0; i < waits; i++)
            f[1 + i] = (struct pollfd){ .fd = waiting[i], .events = POLLIN };
        unsigned gone = plat_millis() - from;
        if (poll(f, (nfds_t)(1 + waits), gone < (unsigned)ms ? ms - (int)gone : 0) <= 0)
            return 0;
        for (int i = 0; i < waits; i++)
            if (f[1 + i].revents) {
                tcp = take_waiting(i);
                return 1;
            }
        int fd = accept(listener, NULL, NULL);
        if (fd >= 0) {
            struct timeval slow = { .tv_sec = 10 }; /* one that stops reading is given up */
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &slow, sizeof slow);
            if (waits == WAITING)
                close(take_waiting(0));
            waiting[waits++] = fd;
        }
    }
}

void plat_tcp_unlisten(void)
{
    while (waits)
        close(take_waiting(0));
    if (listener >= 0)
        close(listener);
    listener = -1;
}

int plat_random(void *p, size_t n)
{
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t got = fd < 0 ? -1 : read(fd, p, n);
    if (fd >= 0)
        close(fd);
    return got == (ssize_t)n ? PLAT_OK : PLAT_EIO;
}

int plat_poll_byte(void)
{
    struct pollfd f = { .fd = STDIN_FILENO, .events = POLLIN };
    unsigned char c;
    return poll(&f, 1, 0) == 1 && read(STDIN_FILENO, &c, 1) == 1 ? c : -1;
}

void *plat_lent(void)
{
    static _Alignas(16) char ram[PLAT_LENT];
    return ram;
}

/* A pretend 4 MB flash: the file /.flash when a test made one, else memory that is lost. Like the chip, erasing sets
 * all bits and programming only clears them. */
#define FLASH_SIZE 0x400000u
static unsigned char *flash;

static unsigned char *chip(void)
{
    static int real;
    if (real)
        return flash;
    int fd = openat(root_fd, ".flash", O_RDWR | O_NOFOLLOW);
    struct stat st;
    void *m = MAP_FAILED;
    if (fd >= 0 && !fstat(fd, &st) && st.st_size == FLASH_SIZE)
        m = mmap(NULL, FLASH_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (fd >= 0)
        close(fd);
    if (m != MAP_FAILED) {
        real = 1;
        flash = m;
    } else if (!flash) {
        if ((m = mmap(NULL, FLASH_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0)) == MAP_FAILED)
            abort();
        flash = memset(m, 0xFF, FLASH_SIZE);
    }
    return flash;
}

const unsigned char *plat_flash(uint32_t off) { return chip() + off; }

int plat_flash_erase(uint32_t off)
{
    memset(chip() + off, 0xFF, 4096);
    return 0;
}

int plat_flash_program(uint32_t off, const uint8_t *page)
{
    for (int i = 0; i < 256; i++)
        chip()[off + i] &= page[i];
    return 0;
}

uint32_t plat_flash_spare(void) { return 0x101000u; }

void plat_restart(void)
{
    plat_shutdown();
    exit(0);
}
