/* Files on NOR flash: two slots, the one in use holds a snapshot and a journal.
 *
 * Snapshot: header page, file data, directory. Behind it entries, each from a fresh page: header
 * page, the new file's data (if any), a whole new directory. The newest directory is the files.
 * The header page is programmed LAST, so a cut before it leaves the state before. An entry counts
 * only if its data CRC is right, its seq is the last one + 1 and its header CRC starts from the
 * CRC of the header before it: what an earlier life of the slot left behind never fits.
 * A sector is erased when the writing enters it. Mount stops at the first page that is no next
 * entry; if the rest of that sector is not erased (a cut, a file given up) nothing is appended.
 * Then, or when an entry does not fit, all live files go into the other slot as a new snapshot
 * (seq goes on; mount takes the snapshot with the higher one). The other slot is needed only then.
 * A new file that outgrows the slot moves there, with what it has so far, and goes on as the
 * start of that snapshot. Cuts: during an entry the slot in use keeps its old entries, during a
 * full copy it is not touched; so the files are always the old or the new ones. */
#include <string.h>

#include "flashfs.h"
#include "os.h"

#define MAGIC 0x31534650u /* "PFS1": a snapshot */
#define ENTRY 0x31454650u /* "PFE1": a journal entry */
#define READERS 4
#define WRITER 100

typedef struct {
    uint32_t magic, seq, len, dir_off, count, data_crc, head_crc;
} header;

typedef struct {
    uint8_t type, plen, zero[2];
    uint32_t off, size; /* off: from the start of the slot */
} record;               /* followed by plen path bytes */

typedef struct {
    record r;
    const char *path; /* in flash, not terminated */
} entry;

static struct {
    int active; /* slot holding the current files, -1: none yet */
    header head; /* the newest one: of the snapshot or of the last entry */
    uint32_t end; /* where the next entry starts */
    int dirty;    /* nothing can be appended: the next change copies all */
    /* what is being written: a snapshot (start 0) or an entry of the slot in use */
    int target, err;
    uint32_t start, pos, crc;
    uint8_t page[FFS_PAGE];
    /* a new file, not yet in any directory: its data is behind the header page at start */
    int pending, writing;
    uint32_t pending_size;
    char pending_path[OS_PATH_MAX];
    struct {
        int used;
        const uint8_t *data;
        uint32_t size, at;
    } readers[READERS];
} fsys;

static uint32_t crc32(uint32_t crc, const uint8_t *p, size_t n)
{
    static const uint32_t t[16] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
        0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
        0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c };
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ t[crc & 15];
        crc = (crc >> 4) ^ t[crc & 15];
    }
    return ~crc;
}

static const uint8_t *slot_base(int slot)
{
    /* slot 2: files saved by the old 512 KB layout, only ever read */
    return flash_base() + (slot == 2 ? FFS_OLD_SLOT1 : (uint32_t)slot * FFS_SLOT);
}

/* seed: 0 for a snapshot, the CRC of the header before for an entry */
static uint32_t head_crc(const header *h, uint32_t seed)
{
    return crc32(seed, (const uint8_t *)h, offsetof(header, head_crc));
}

static int valid(int slot, uint32_t at, uint32_t seed, header *h)
{
    const uint8_t *p = slot_base(slot) + at;
    memcpy(h, p, sizeof *h);
    return h->magic == (at ? ENTRY : MAGIC) && h->head_crc == head_crc(h, seed) &&
           h->len <= FFS_SLOT - FFS_PAGE - at && crc32(0, p + FFS_PAGE, h->len) == h->data_crc;
}

static uint32_t whole_pages(uint32_t n)
{
    return (n + FFS_PAGE - 1) / FFS_PAGE * FFS_PAGE;
}

/* From the end of the journal to the next sector (which is erased before use). */
static int tail_erased(void)
{
    const uint8_t *p = slot_base(fsys.active);
    for (uint32_t i = fsys.end; i % FFS_SECTOR; i++)
        if (p[i] != 0xFF)
            return 0;
    return 1;
}

void flashfs_mount(void)
{
    memset(&fsys, 0, sizeof fsys);
    fsys.active = -1;
    fsys.dirty = 1;
    for (int s = 0; s < 3; s++) {
        header h;
        if (s == 2 && fsys.active == 0)
            break; /* slot 0 exists only in the new layout */
        if (valid(s, 0, 0, &h) && (fsys.active < 0 || h.seq > fsys.head.seq)) {
            fsys.active = s;
            fsys.head = h;
        }
    }
    if (fsys.active != 0 && fsys.active != 1)
        return; /* no files yet, or the old layout: only ever read */
    header h;
    fsys.end = whole_pages(FFS_PAGE + fsys.head.len);
    while (fsys.end < FFS_SLOT && valid(fsys.active, fsys.end, fsys.head.head_crc, &h) &&
           h.seq == fsys.head.seq + 1) {
        fsys.head = h;
        fsys.end = whole_pages(fsys.end + FFS_PAGE + h.len);
    }
    fsys.dirty = !tail_erased();
}

int flashfs_spare(void)
{
    return fsys.active == 0 ? 1 : 0;
}

/* ---- the current snapshot ---- */

/* Walks the directory: start with *i = 0, *at = 0. */
static int next_entry(uint32_t *i, uint32_t *at, entry *e)
{
    if (fsys.active < 0 || *i >= fsys.head.count)
        return 0;
    const uint8_t *p = slot_base(fsys.active) + fsys.head.dir_off + *at;
    memcpy(&e->r, p, sizeof e->r);
    e->path = (const char *)p + sizeof e->r;
    *at += (uint32_t)sizeof e->r + e->r.plen;
    ++*i;
    return 1;
}

static int same(const entry *e, const char *path, size_t n)
{
    return e->r.plen == n && !memcmp(e->path, path, n);
}

static int below(const entry *e, const char *dir, size_t n) /* inside dir */
{
    return e->r.plen > n && !memcmp(e->path, dir, n) && e->path[n] == '/';
}

static int find_n(const char *path, size_t n, entry *e)
{
    uint32_t i = 0, at = 0;
    while (next_entry(&i, &at, e))
        if (same(e, path, n))
            return 1;
    return 0;
}

static int is_pending(const char *path)
{
    return fsys.pending && !strcmp(path, fsys.pending_path);
}

/* PLAT_OK with *type and *size, else why the path does not exist. */
static int lookup(const char *path, int *type, uint32_t *size)
{
    entry e;
    *size = 0;
    if (!strcmp(path, "/")) {
        *type = PLAT_DIR;
        return PLAT_OK;
    }
    for (const char *s = strchr(path + 1, '/'); s; s = strchr(s + 1, '/')) {
        if (!find_n(path, (size_t)(s - path), &e))
            return PLAT_ENOENT;
        if (e.r.type != PLAT_DIR)
            return PLAT_ENOTDIR;
    }
    if (is_pending(path)) {
        *type = PLAT_FILE;
        *size = fsys.pending_size;
        return PLAT_OK;
    }
    if (!find_n(path, strlen(path), &e))
        return PLAT_ENOENT;
    *type = e.r.type;
    *size = e.r.size;
    return PLAT_OK;
}

static int parent_ok(const char *path)
{
    char parent[OS_PATH_MAX];
    size_t n = (size_t)(strrchr(path, '/') - path);
    if (strlen(path) >= OS_PATH_MAX)
        return PLAT_ENAMETOOLONG;
    memcpy(parent, path, n);
    parent[n] = '\0';
    int type;
    uint32_t size;
    int r = n ? lookup(parent, &type, &size) : PLAT_OK;
    if (r == PLAT_OK && n && type != PLAT_DIR)
        r = PLAT_ENOTDIR;
    return r;
}

/* ---- writing a snapshot or an entry ---- */

/* full: a new snapshot in the other slot; else an entry at the end of the journal */
static void stream_begin(int full)
{
    fsys.target = full ? flashfs_spare() : fsys.active;
    fsys.start = full ? 0 : fsys.end;
    fsys.pos = fsys.start + FFS_PAGE;
    fsys.crc = 0;
    fsys.err = PLAT_OK;
    if (fsys.start % FFS_SECTOR == 0 && flash_erase((uint32_t)fsys.target * FFS_SLOT + fsys.start))
        fsys.err = PLAT_EIO;
}

static int can_append(void)
{
    return !fsys.dirty && fsys.end <= FFS_SLOT - FFS_PAGE;
}

static void flush_page(uint32_t at)
{
    uint32_t off = (uint32_t)fsys.target * FFS_SLOT + at;
    if (at % FFS_SECTOR == 0 && flash_erase(off))
        fsys.err = PLAT_EIO;
    else if (flash_program(off, fsys.page))
        fsys.err = PLAT_EIO;
}

/* the last, unfinished page */
static void flush_rest(void)
{
    uint32_t used = fsys.pos % FFS_PAGE;
    if (used) {
        memset(fsys.page + used, 0xFF, FFS_PAGE - used);
        flush_page(fsys.pos - used);
    }
}

static void stream_put(const void *data, size_t n)
{
    const uint8_t *p = data;
    if (fsys.err == PLAT_OK && n > FFS_SLOT - fsys.pos)
        fsys.err = PLAT_ENOSPC;
    while (n && fsys.err == PLAT_OK) {
        uint32_t used = fsys.pos % FFS_PAGE;
        size_t k = FFS_PAGE - used < n ? FFS_PAGE - used : n;
        memcpy(fsys.page + used, p, k); /* p may be in flash */
        fsys.crc = crc32(fsys.crc, fsys.page + used, k);
        fsys.pos += (uint32_t)k;
        p += k;
        n -= k;
        if (fsys.pos % FFS_PAGE == 0)
            flush_page(fsys.pos - FFS_PAGE);
    }
}

static int stream_commit(uint32_t dir_off, uint32_t count)
{
    int full = !fsys.start;
    uint32_t seed = full ? 0 : fsys.head.head_crc;
    if (fsys.err == PLAT_OK)
        flush_rest();
    if (fsys.err == PLAT_OK) {
        header h = { full ? MAGIC : ENTRY, fsys.head.seq + 1, fsys.pos - fsys.start - FFS_PAGE,
                     dir_off, count, fsys.crc, 0 };
        h.head_crc = head_crc(&h, seed);
        memset(fsys.page, 0xFF, FFS_PAGE);
        memcpy(fsys.page, &h, sizeof h);
        header back;
        if (flash_program((uint32_t)fsys.target * FFS_SLOT + fsys.start, fsys.page) ||
            !valid(fsys.target, fsys.start, seed, &back)) {
            fsys.err = PLAT_EIO;
        } else {
            fsys.active = fsys.target;
            fsys.head = back;
            fsys.end = whole_pages(fsys.pos);
            fsys.dirty = 0;
        }
    }
    if (fsys.err != PLAT_OK && !full)
        fsys.dirty = !tail_erased();
    return fsys.err;
}

/* The new file does not fit behind the journal: it moves to the start of the other slot,
 * where it goes on as the first data of a new snapshot. */
static void spill(void)
{
    uint32_t from = fsys.start + FFS_PAGE;
    flush_rest();
    if (fsys.err == PLAT_EIO)
        return; /* what would be copied is not all there */
    stream_begin(1);
    stream_put(slot_base(fsys.active) + from, fsys.pending_size);
    fsys.dirty = !tail_erased();
}

typedef struct {
    const char *drop;     /* leave this entry out */
    const char *from, *to; /* rename from (and what is inside) to to */
    const char *mkdir;    /* add this directory */
    int add_pending;      /* add the pending file as `to` */
} change;

/* The entry's path after the change, or 0 if it is left out. */
static size_t mapped(const change *c, const entry *e, char *out)
{
    if (c->drop && same(e, c->drop, strlen(c->drop)))
        return 0;
    size_t n = c->from ? strlen(c->from) : 0;
    if (c->from && (same(e, c->from, n) || below(e, c->from, n))) {
        size_t m = strlen(c->to), rest = e->r.plen - n;
        if (m + rest >= OS_PATH_MAX) {
            fsys.err = PLAT_ENAMETOOLONG;
            return 0;
        }
        memcpy(out, c->to, m);
        memcpy(out + m, e->path + n, rest);
        return m + rest;
    }
    memcpy(out, e->path, e->r.plen);
    return e->r.plen;
}

static void put_record(int type, const char *path, size_t plen, uint32_t off, uint32_t size)
{
    record r = { (uint8_t)type, (uint8_t)plen, { 0, 0 }, off, size };
    stream_put(&r, sizeof r);
    stream_put(path, plen);
}

/* Writes the change into the open stream: a snapshot takes all file data with it, an entry
 * leaves the data where it is. With add_pending the stream already holds the new file's. */
static int write_change(const change *c)
{
    char path[OS_PATH_MAX];
    entry e;
    uint32_t i = 0, at = 0, count = 0;
    int full = !fsys.start;
    while (full && next_entry(&i, &at, &e))
        if (mapped(c, &e, path) && e.r.type == PLAT_FILE)
            stream_put(slot_base(fsys.active) + e.r.off, e.r.size);

    uint32_t dir_off = fsys.pos, data = fsys.start + FFS_PAGE;
    if (c->add_pending) {
        put_record(PLAT_FILE, c->to, strlen(c->to), data, fsys.pending_size);
        data += fsys.pending_size;
        count++;
    }
    i = at = 0;
    while (next_entry(&i, &at, &e)) {
        size_t n = mapped(c, &e, path);
        if (!n)
            continue;
        put_record(e.r.type, path, n, full ? data : e.r.off, e.r.size);
        data += e.r.size;
        count++;
    }
    if (c->mkdir) {
        put_record(PLAT_DIR, c->mkdir, strlen(c->mkdir), data, 0);
        count++;
    }
    return stream_commit(dir_off, count);
}

/* Appends the change; copies everything only when that cannot be done. */
static int apply(const change *c)
{
    if (c->add_pending) {
        int r = write_change(c), was_entry = fsys.start != 0;
        if (r != PLAT_ENOSPC || !was_entry)
            return r;
        spill();
        return write_change(c);
    }
    if (can_append()) {
        stream_begin(0);
        int r = write_change(c);
        if (r != PLAT_ENOSPC)
            return r;
    }
    stream_begin(1);
    return write_change(c);
}

/* ---- the record outside the files: magic, length, CRC, bytes ---- */

#define NET_MAGIC 0x3154454eu /* "NET1" */

int plat_net_save(const void *buf, size_t n)
{
    uint8_t page[FFS_PAGE];
    uint32_t head[3] = { NET_MAGIC, (uint32_t)n, 0 };
    if (n > sizeof page - sizeof head)
        return PLAT_EINVAL;
    if (flash_erase(FFS_NET))
        return PLAT_EIO;
    if (!n)
        return PLAT_OK;
    head[2] = crc32(0, buf, n);
    memset(page, 0xFF, sizeof page);
    memcpy(page, head, sizeof head);
    memcpy(page + sizeof head, buf, n);
    int failed = flash_program(FFS_NET, page);
    memset(page, 0, sizeof page);
    return failed ? PLAT_EIO : PLAT_OK;
}

int plat_net_load(void *buf, size_t n)
{
    uint32_t head[3];
    const uint8_t *p = flash_base() + FFS_NET;
    memcpy(head, p, sizeof head);
    if (head[0] != NET_MAGIC || head[1] != n || n > FFS_PAGE - sizeof head ||
        head[2] != crc32(0, p + sizeof head, n))
        return PLAT_ENOENT;
    memcpy(buf, p + sizeof head, n);
    return PLAT_OK;
}

/* ---- plat.h ---- */

int plat_stat(const char *path, plat_info *out)
{
    uint32_t size;
    int r = lookup(path, &out->type, &size);
    out->size = (long)size;
    return r;
}

int plat_open(const char *path, int mode)
{
    int type;
    uint32_t size;
    int r = lookup(path, &type, &size);
    if (mode == PLAT_CREATE_NEW) {
        if (r == PLAT_OK)
            return PLAT_EEXIST;
        if (r != PLAT_ENOENT)
            return r;
        if ((r = parent_ok(path)) != PLAT_OK)
            return r;
        if (fsys.pending)
            return PLAT_EIO;
        stream_begin(!can_append());
        if (fsys.err != PLAT_OK)
            return fsys.err;
        fsys.pending = fsys.writing = 1;
        fsys.pending_size = 0;
        memcpy(fsys.pending_path, path, strlen(path) + 1);
        return WRITER;
    }
    if (r != PLAT_OK)
        return r;
    if (type == PLAT_DIR)
        return PLAT_EISDIR;
    entry e;
    if (!find_n(path, strlen(path), &e))
        return PLAT_EIO; /* pending files cannot be read */
    for (int h = 0; h < READERS; h++) {
        if (fsys.readers[h].used)
            continue;
        fsys.readers[h].used = 1;
        fsys.readers[h].data = slot_base(fsys.active) + e.r.off;
        fsys.readers[h].size = e.r.size;
        fsys.readers[h].at = 0;
        return h;
    }
    return PLAT_EIO;
}

long plat_read(int h, void *buf, size_t n)
{
    if (h < 0 || h >= READERS || !fsys.readers[h].used)
        return PLAT_EINVAL;
    size_t left = fsys.readers[h].size - fsys.readers[h].at;
    if (n > left)
        n = left;
    memcpy(buf, fsys.readers[h].data + fsys.readers[h].at, n);
    fsys.readers[h].at += (uint32_t)n;
    return (long)n;
}

int plat_file_write(int h, const void *buf, size_t n)
{
    if (h != WRITER || !fsys.writing)
        return PLAT_EINVAL;
    if (fsys.err == PLAT_OK && fsys.start && n > FFS_SLOT - fsys.pos)
        spill();
    stream_put(buf, n);
    if (fsys.err == PLAT_OK)
        fsys.pending_size += (uint32_t)n;
    return fsys.err;
}

int plat_close(int h)
{
    if (h == WRITER && fsys.writing) {
        fsys.writing = 0;
        return fsys.err;
    }
    if (h < 0 || h >= READERS || !fsys.readers[h].used)
        return PLAT_EINVAL;
    fsys.readers[h].used = 0;
    return PLAT_OK;
}

int plat_list(const char *path, plat_list_fn fn, void *ctx)
{
    int type;
    uint32_t size;
    int r = lookup(path, &type, &size);
    if (r != PLAT_OK)
        return r;
    if (type != PLAT_DIR)
        return PLAT_ENOTDIR;
    size_t n = strcmp(path, "/") ? strlen(path) : 0;
    uint32_t i = 0, at = 0;
    entry e;
    while (next_entry(&i, &at, &e)) {
        if (!below(&e, path, n) || memchr(e.path + n + 1, '/', e.r.plen - n - 1))
            continue;
        char name[OS_PATH_MAX];
        memcpy(name, e.path + n + 1, e.r.plen - n - 1);
        name[e.r.plen - n - 1] = '\0';
        plat_info info = { e.r.type, (long)e.r.size };
        fn(name, &info, ctx);
    }
    return PLAT_OK;
}

static int empty_dir(const char *path)
{
    size_t n = strlen(path);
    uint32_t i = 0, at = 0;
    entry e;
    while (next_entry(&i, &at, &e))
        if (below(&e, path, n))
            return 0;
    return 1;
}

int plat_remove(const char *path)
{
    if (is_pending(path)) {
        fsys.pending = fsys.writing = 0;
        if (fsys.start) /* what it wrote stays behind the journal */
            fsys.dirty = !tail_erased();
        return PLAT_OK;
    }
    int type;
    uint32_t size;
    int r = lookup(path, &type, &size);
    if (r != PLAT_OK)
        return r;
    if (!strcmp(path, "/"))
        return PLAT_EACCES;
    if (type == PLAT_DIR && !empty_dir(path))
        return PLAT_ENOTEMPTY;
    if (fsys.pending)
        return PLAT_EIO;
    change c = { .drop = path };
    return apply(&c);
}

int plat_mkdir(const char *path)
{
    int type;
    uint32_t size;
    int r = lookup(path, &type, &size);
    if (r == PLAT_OK)
        return PLAT_EEXIST;
    if (r != PLAT_ENOENT)
        return r;
    if ((r = parent_ok(path)) != PLAT_OK)
        return r;
    if (fsys.pending)
        return PLAT_EIO;
    change c = { .mkdir = path };
    return apply(&c);
}

int plat_rename(const char *from, const char *to)
{
    int type, to_type = 0;
    uint32_t size, to_size;
    int r = lookup(from, &type, &size);
    if (r != PLAT_OK)
        return r;
    if (!strcmp(from, to))
        return PLAT_OK;
    if ((r = parent_ok(to)) != PLAT_OK)
        return r;
    size_t n = strlen(from);
    if (!strcmp(from, "/") || (!strncmp(to, from, n) && to[n] == '/'))
        return PLAT_EINVAL;
    r = lookup(to, &to_type, &to_size);
    if (r == PLAT_OK) {
        if (type == PLAT_DIR && to_type != PLAT_DIR)
            return PLAT_ENOTDIR;
        if (type != PLAT_DIR && to_type == PLAT_DIR)
            return PLAT_EISDIR;
        if (to_type == PLAT_DIR && !empty_dir(to))
            return PLAT_ENOTEMPTY;
    }
    if (is_pending(from)) {
        if (fsys.writing)
            return PLAT_EIO;
        change c = { .drop = to, .to = to, .add_pending = 1 };
        r = apply(&c);
        fsys.pending = 0;
        return r;
    }
    if (fsys.pending)
        return PLAT_EIO;
    change c = { .drop = to, .from = from, .to = to };
    return apply(&c);
}
