/* Everything the OS needs from the machine. plat_posix.c implements it on a
 * host; plat_pico.c will implement it on the Pico 2 W.
 *
 * Paths are absolute inside the sandbox ("/", "/a/b") and already normalized:
 * no ".", "..", or empty parts. An implementation must still never leave the
 * sandbox. */
#ifndef PLAT_H
#define PLAT_H

#include <stddef.h>

/* Keys: 0..255 are raw bytes (including control codes); the rest are below. */
enum {
    KEY_EOF = -1,
    KEY_UP = 256, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END,
    KEY_DELETE, KEY_ENTER, KEY_BACKSPACE, KEY_NONE
};

enum {
    PLAT_OK = 0, PLAT_ENOENT = -1, PLAT_EEXIST = -2, PLAT_ENOTDIR = -3,
    PLAT_EISDIR = -4, PLAT_ENOTEMPTY = -5, PLAT_EACCES = -6, PLAT_ENOSPC = -7,
    PLAT_ENAMETOOLONG = -8, PLAT_ELINK = -9, PLAT_EINVAL = -10, PLAT_EIO = -11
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
void plat_write(const char *s, size_t n);
void plat_screen_size(int *rows, int *cols);

int plat_stat(const char *path, plat_info *out);
int plat_open(const char *path, int mode);          /* handle >= 0, or error */
long plat_read(int h, void *buf, size_t n);         /* bytes, 0 = end, or error */
int plat_file_write(int h, const void *buf, size_t n); /* all of n, or error */
int plat_close(int h);                              /* reports lost writes */
int plat_list(const char *path, plat_list_fn fn, void *ctx);
int plat_remove(const char *path);                  /* file or empty directory */
int plat_mkdir(const char *path);
int plat_rename(const char *from, const char *to);  /* replaces a file atomically */

#endif
