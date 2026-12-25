#include <string.h>

#include "os.h"

const char *fs_error(int err)
{
    switch (err) {
    case PLAT_ENOENT: return "no such file or directory";
    case PLAT_EEXIST: return "already exists";
    case PLAT_ENOTDIR: return "not a directory";
    case PLAT_EISDIR: return "is a directory";
    case PLAT_ENOTEMPTY: return "directory not empty";
    case PLAT_EACCES: return "permission denied";
    case PLAT_ENOSPC: return "no space left or file too big";
    case PLAT_ENAMETOOLONG: return "name too long";
    case PLAT_ELINK: return "links are not allowed";
    case PLAT_EINVAL: return "invalid path or file type";
    default: return "input/output error";
    }
}

int fs_resolve(const char *cwd, const char *arg, char *out)
{
    size_t len = 0; /* out holds "" for the root, else "/a/b" */
    if (!*arg)
        return PLAT_ENOENT;
    if (arg[0] != '/' && strcmp(cwd, "/") != 0) {
        len = strlen(cwd);
        memcpy(out, cwd, len);
    }
    const char *p = arg;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        if (n == 2 && p[0] == '.' && p[1] == '.') {
            if (len == 0)
                return PLAT_EINVAL; /* would leave the root */
            while (out[--len] != '/')
                ;
        } else if (n > 0 && !(n == 1 && p[0] == '.')) {
            if (n >= OS_PATH_MAX || len + 1 + n >= OS_PATH_MAX)
                return PLAT_ENAMETOOLONG;
            out[len++] = '/';
            memcpy(out + len, p, n);
            len += n;
        }
        p += n;
        if (*p == '/')
            p++;
    }
    if (len == 0)
        out[len++] = '/';
    out[len] = '\0';
    return PLAT_OK;
}

int fs_name_ok(const char *path)
{
    const char *slash = strrchr(path, '/');
    return strlen(slash ? slash + 1 : path) < OS_NAME_MAX;
}

int fs_begin(fs_writer *w, const char *dest)
{
    w->h = -1;
    w->dest = dest;
    w->err = PLAT_OK;

    plat_info info;
    int r = plat_stat(dest, &info);
    if (r == PLAT_OK && info.type != PLAT_FILE)
        return w->err = info.type == PLAT_DIR ? PLAT_EISDIR : PLAT_EINVAL;
    if (r != PLAT_OK && r != PLAT_ENOENT)
        return w->err = r;
    if (!fs_name_ok(dest))
        return w->err = PLAT_ENAMETOOLONG;

    size_t dir = (size_t)(strrchr(dest, '/') - dest) + 1;
    if (dir + sizeof ".~tmp0" > sizeof w->tmp)
        return w->err = PLAT_ENAMETOOLONG;
    memcpy(w->tmp, dest, dir);
    memcpy(w->tmp + dir, ".~tmp0", sizeof ".~tmp0");
    /* never overwrite a leftover: it may be the only copy of something */
    for (char i = '0'; i <= '9'; i++) {
        w->tmp[dir + 5] = i;
        w->h = plat_open(w->tmp, PLAT_CREATE_NEW);
        if (w->h != PLAT_EEXIST)
            break;
    }
    if (w->h < 0)
        w->err = w->h;
    return w->err;
}

void fs_put(fs_writer *w, const void *data, size_t n)
{
    if (w->err == PLAT_OK && n)
        w->err = plat_file_write(w->h, data, n);
}

int fs_append_file(fs_writer *w, const char *path)
{
    char buf[256];
    int h = plat_open(path, PLAT_READ);
    if (h < 0)
        return h;
    long n;
    while ((n = plat_read(h, buf, sizeof buf)) > 0 && w->err == PLAT_OK)
        fs_put(w, buf, (size_t)n);
    plat_close(h);
    if (n < 0 && w->err == PLAT_OK)
        w->err = (int)n;
    return w->err;
}

void fs_abort(fs_writer *w)
{
    if (w->h >= 0) {
        plat_close(w->h);
        plat_remove(w->tmp);
        w->h = -1;
    }
}

int fs_commit(fs_writer *w)
{
    if (w->h < 0)
        return w->err;
    int closed = plat_close(w->h);
    w->h = -1;
    if (w->err == PLAT_OK)
        w->err = closed;
    if (w->err == PLAT_OK)
        w->err = plat_rename(w->tmp, w->dest);
    if (w->err != PLAT_OK)
        plat_remove(w->tmp);
    return w->err;
}

long fs_slurp(const char *path, char *buf, size_t n)
{
    int h = plat_open(path, PLAT_READ);
    if (h < 0)
        return h;
    size_t len = 0;
    long got;
    while (len < n && (got = plat_read(h, buf + len, n - len)) != 0) {
        if (got < 0) {
            plat_close(h);
            return got;
        }
        len += (size_t)got;
    }
    plat_close(h);
    return (long)len;
}

static fs_writer saver; /* holds a path: too big for the Pico's stack */

size_t fs_ram(void)
{
    return sizeof saver;
}

int fs_save(const char *path, const void *data, size_t n)
{
    if (fs_begin(&saver, path) == PLAT_OK)
        fs_put(&saver, data, n);
    return fs_commit(&saver);
}

int fs_copy(const char *from, const char *to)
{
    int r = fs_begin(&saver, to);
    if (r == PLAT_OK)
        r = fs_append_file(&saver, from);
    if (r == PLAT_OK)
        return fs_commit(&saver);
    fs_abort(&saver);
    return r;
}
