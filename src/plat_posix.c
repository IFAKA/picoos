/* The only file allowed to include POSIX headers. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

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
    int c = read_byte(-1);
    if (c < 0)
        return KEY_EOF;
    if (c == '\r' || c == '\n')
        return KEY_ENTER;
    if (c == 127 || c == 8)
        return KEY_BACKSPACE;
    if (c != 27)
        return c;

    int intro = read_byte(50);
    if (intro != '[' && intro != 'O')
        return KEY_NONE;
    int param = 0, final, more = 0;
    for (;;) {
        final = read_byte(50);
        if (final < 0)
            return KEY_NONE;
        if (final >= '0' && final <= '9') {
            if (!more && param < 1000)
                param = param * 10 + final - '0';
        } else if (final == ';') {
            more = 1;
        } else {
            break;
        }
    }
    switch (final) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '~':
        if (param == 1 || param == 7) return KEY_HOME;
        if (param == 4 || param == 8) return KEY_END;
        if (param == 3) return KEY_DELETE;
        return KEY_NONE;
    default: return KEY_NONE;
    }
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
