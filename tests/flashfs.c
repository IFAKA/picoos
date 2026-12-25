/* src/flashfs.c on a pretend NOR flash, against a plain list of the files that should be there. The
 * power goes in every single erase and program of a change: then the files are the old or the new ones,
 * nothing else, and the next change works. A slot is 16 KB here (1 MB on the Pico): soon full. */
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flashfs.h"
#include "os.h"

static uint8_t chip[FFS_REGION];
static long ops, erases, cuts;
static long cut, refuse; /* in this operation the power goes; the flash says no (0: never) */
static int torn; /* what a cut operation leaves. 0: the first half is done; 1: any of the bits */
static jmp_buf off;

static unsigned rnd(void)
{
    static unsigned x = 12345;
    x ^= x << 13;
    x ^= x >> 17;
    return x ^= x << 5;
}

const uint8_t *flash_base(void) { return chip; }

/* NOR: an erase sets a sector to 0xFF, a program only clears bits */
static int operation(uint32_t at, const uint8_t *page)
{
    uint32_t n = page ? FFS_PAGE : FFS_SECTOR;
    assert(at % n == 0 && at + n <= FFS_REGION);
    if (++ops == refuse)
        return 1;
    int last = ops == cut;
    erases += !page;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t was = chip[at + i], will = page ? was & page[i] : 0xFF;
        assert(!page || was == 0xFF || page[i] == 0xFF);
        uint8_t done = !last ? 0xFF : torn ? (uint8_t)rnd() : i < n / 2 ? 0xFF : 0;
        chip[at + i] = (uint8_t)((will & done) | (was & ~done));
    }
    if (last)
        longjmp(off, 1);
    return 0;
}

int flash_erase(uint32_t at) { return operation(at, NULL); }
int flash_program(uint32_t at, const uint8_t *page) { return operation(at, page); }

/* ---- the files that should be there ---- */

typedef struct {
    char path[32];
    int dir;
    uint32_t size, seed;
} file;

typedef struct {
    int n;
    file f[48];
} files;

static files now;

static uint8_t byte(uint32_t seed, uint32_t i) { return (uint8_t)(((seed << 16 ^ i) * 2654435761u) >> 24); }

static file *find(files *m, const char *path)
{
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->f[i].path, path))
            return &m->f[i];
    return NULL;
}

struct walk {
    files *m;
    const char *dir;
    int seen, wrong;
};

static void look(const char *name, const plat_info *info, void *ctx)
{
    struct walk *w = ctx, in = { w->m, NULL, 0, 0 };
    char path[OS_PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", w->dir, name);
    file *f = find(w->m, path);
    w->seen++;
    if (!f || f->dir != (info->type == PLAT_DIR) || (!f->dir && f->size != (uint32_t)info->size)) {
        w->wrong++;
        return;
    }
    if (f->dir) {
        in.dir = path;
        assert(plat_list(path, look, &in) == PLAT_OK);
        w->seen += in.seen;
        w->wrong += in.wrong;
        return;
    }
    uint8_t buf[777];
    long n, at = 0;
    int h = plat_open(path, PLAT_READ);
    assert(h >= 0);
    while ((n = plat_read(h, buf, sizeof buf)) > 0)
        for (long i = 0; i < n; i++, at++)
            w->wrong += buf[i] != byte(f->seed, (uint32_t)at);
    w->wrong += n < 0 || at != info->size;
    plat_close(h);
}

/* these are the files, and there is no other */
static int same(files *m)
{
    struct walk w = { m, "", 0, 0 };
    assert(plat_list("/", look, &w) == PLAT_OK);
    return !w.wrong && w.seen == m->n;
}

static int holds(files *m) /* ... after a start */
{
    flashfs_mount();
    return same(m);
}

static void go_back(const uint8_t *image, const files *m)
{
    memcpy(chip, image, sizeof chip);
    now = *m;
    flashfs_mount();
}

static void no_files(void)
{
    memset(chip, 0xFF, sizeof chip);
    now.n = 0;
    flashfs_mount();
}

/* ---- changes ---- */

typedef struct {
    enum { SAVE, GIVE_UP, REMOVE, MKDIR, MOVE } what;
    const char *path, *to;
    uint32_t size, seed;
} change;

static int make(const change *c)
{
    fs_writer w;
    uint8_t buf[300];
    if (c->what == REMOVE)
        return plat_remove(c->path);
    if (c->what == MKDIR)
        return plat_mkdir(c->path);
    if (c->what == MOVE)
        return plat_rename(c->path, c->to);
    int r = fs_begin(&w, c->path);
    for (uint32_t i = 0, n; r == PLAT_OK && i < c->size; i += n) {
        for (n = 0; n < sizeof buf && i + n < c->size; n++)
            buf[n] = byte(c->seed, i + n);
        fs_put(&w, buf, n);
        r = w.err;
    }
    if (c->what == SAVE)
        return fs_commit(&w);
    fs_abort(&w);
    return r;
}

static void should(files *m, const change *c)
{
    file *f = find(m, c->path);
    size_t n = strlen(c->path);
    if (c->what == SAVE || c->what == MKDIR) {
        if (!f) {
            assert(m->n < (int)(sizeof m->f / sizeof *m->f));
            f = &m->f[m->n++];
        }
        snprintf(f->path, sizeof f->path, "%s", c->path);
        f->dir = c->what == MKDIR;
        f->size = c->size;
        f->seed = c->seed;
    } else if (c->what == REMOVE) {
        *f = m->f[--m->n];
    } else if (c->what == MOVE) {
        file *over = find(m, c->to);
        if (over)
            *over = m->f[--m->n];
        for (int i = 0; i < m->n; i++)
            if (!strncmp(m->f[i].path, c->path, n) && (m->f[i].path[n] == '/' || !m->f[i].path[n])) {
                char rest[32];
                snprintf(rest, sizeof rest, "%s", m->f[i].path + n);
                assert((size_t)snprintf(m->f[i].path, sizeof m->f[i].path, "%s%s", c->to, rest) < sizeof rest);
            }
    }
}

/* one change; the power goes in operation `at` (0: it stays). 1 when it went. */
static int run(const change *c, long at, int *err)
{
    static int r;
    ops = erases = 0;
    cut = at;
    int went = setjmp(off);
    if (!went)
        r = make(c);
    cuts += went;
    cut = 0;
    if (err)
        *err = r;
    return went;
}

static void do_it(const change *c)
{
    int r;
    run(c, 0, &r);
    assert(r == PLAT_OK);
    should(&now, c);
    assert(same(&now) && holds(&now));
}

/* does this change, made now, go to the other slot? */
static int moves(const change *c)
{
    static uint8_t was[FFS_REGION];
    static files old;
    memcpy(was, chip, sizeof chip);
    old = now;
    int spare = flashfs_spare();
    do_it(c);
    int moved = flashfs_spare() != spare;
    go_back(was, &old);
    return moved;
}

/* The change with the power cut in each of its operations, and `twice`: after each of these a second one,
 * cut in each of its own. At the end it is done, uncut. */
static void sweep(const change *c, int twice)
{
    static uint8_t start[2][FFS_REGION];
    static const change after = { SAVE, "/after", NULL, 90, 77 };
    static files old[2], new[2];
    memcpy(start[twice], chip, sizeof chip);
    flashfs_mount();
    old[twice] = new[twice] = now;
    should(&new[twice], c);
    do_it(c);
    long all = ops;
    assert(all > 0);
    for (int how = 0; how < 2; how++)
        for (long n = 1; n <= all; n++) {
            go_back(start[twice], &old[twice]);
            torn = how;
            assert(run(c, n, NULL));
            int is_new = holds(&new[twice]);
            assert(is_new || same(&old[twice]));
            assert(n > 1 || !is_new || c->what == GIVE_UP);
            if (is_new)
                now = new[twice];
            if (twice)
                sweep(&after, 0);
            else
                do_it(&after);
        }
    go_back(start[twice], &old[twice]);
}

/* ---- tests ---- */

static uint32_t need(const files *m) /* the bytes that count against the limit */
{
    uint32_t n = 0;
    for (int i = 0; i < m->n; i++)
        n += m->f[i].size + 12 + (uint32_t)strlen(m->f[i].path);
    return n;
}

static void fill(void) /* 2 pages of the journal: a header, and data with directory */
{
    static uint32_t k;
    k++;
    do_it(&(change){ SAVE, "/k", NULL, 5 + k % 100, k });
}

/* some files, in this slot */
static void begin(int slot)
{
    static const change files_[] = {
        { SAVE, "/k", NULL, 5, 1 }, { SAVE, "/f", NULL, 2801, 2 }, { MKDIR, "/d", NULL, 0, 0 },
        { SAVE, "/d/x", NULL, 600, 3 }, { SAVE, "/d/y", NULL, 4, 4 },
    };
    no_files();
    for (size_t i = 0; i < sizeof files_ / sizeof *files_; i++)
        do_it(&files_[i]);
    while (flashfs_spare() == slot)
        fill();
}

static const change changes[] = {
    { SAVE, "/f", NULL, 2810, 10 },  { SAVE, "/new", NULL, 1, 11 },   { SAVE, "/d/x", NULL, 0, 0 },
    { GIVE_UP, "/f", NULL, 700, 12 }, { REMOVE, "/d/y", NULL, 0, 0 }, { MKDIR, "/d/z", NULL, 0, 0 },
    { MOVE, "/d", "/e", 0, 0 },       { MOVE, "/f", "/k", 0, 0 },
};

static const change big = { SAVE, "/two", NULL, 6000, 13 };

/* there is room: the change goes behind the journal; the other slot is not touched */
static void test_cut_entry(void)
{
    for (int slot = 0; slot < 2; slot++)
        for (size_t i = 0; i < sizeof changes / sizeof *changes; i++) {
            begin(slot);
            assert(!moves(&changes[i]));
            sweep(&changes[i], 1);
        }
}

/* the slot fills up: with every number of pages left that is too few for the change */
static void test_cut_full(void)
{
    for (int slot = 0; slot < 2; slot++)
        for (size_t i = 0; i < 2 * (sizeof changes / sizeof *changes + 1); i++) {
            const change *c = i / 2 ? &changes[i / 2 - 1] : &big;
            int n = 0;
            if (c->what == GIVE_UP)
                continue;
            begin(slot);
            if (i % 2) /* 3 pages, so that the odd numbers come too */
                do_it(&(change){ SAVE, "/k", NULL, 250, 14 });
            do {
                if (moves(c))
                    sweep(c, 0), n++;
                fill();
            } while (flashfs_spare() != slot);
            assert(n);
        }
}

/* where the first slot is still empty */
static uint32_t end(void)
{
    uint32_t n = FFS_SLOT;
    while (n && chip[n - 1] == 0xFF)
        n--;
    return (n + FFS_PAGE - 1) / FFS_PAGE * FFS_PAGE;
}

/* a small save costs the same however much else is saved */
static void test_cheap(void)
{
    begin(0);
    do_it(&(change){ SAVE, "/big", NULL, FFS_SLOT / 2, 20 });
    while (flashfs_spare() != 1)
        fill();
    do_it(&(change){ SAVE, "/new", NULL, 10, 21 });
    assert(erases <= 1 && ops - erases <= 3);
}

/* one page of an entry did not stay on the flash: it is not taken, and the next change works */
static void test_damaged(void)
{
    static uint8_t was[FFS_REGION];
    static files old;
    begin(0);
    uint32_t from = end();
    old = now;
    do_it(&(change){ SAVE, "/f", NULL, 900, 22 });
    uint32_t to = end();
    assert(to == from + 5 * FFS_PAGE); /* header, 900 bytes and the directory */
    memcpy(was, chip, sizeof chip);
    for (uint32_t at = from; at < to; at += FFS_PAGE) {
        go_back(was, &old);
        chip[at] ^= 1;
        assert(holds(&now));
        fill();
    }
}

/* entries that an earlier life of the slot left right behind this one's are not taken */
static void test_earlier_life(void)
{
    static uint8_t left[FFS_SLOT];
    uint32_t at = 0;
    for (uint32_t life = 1; life <= 2; life++) {
        no_files();
        do_it(&(change){ SAVE, "/k", NULL, 100, life });
        if (life == 2)
            break;
        at = end();
        do_it(&(change){ SAVE, "/s", NULL, 9, 23 });
        memcpy(left, chip, sizeof left);
    }
    assert(end() == at);
    memcpy(chip + at, left + at, sizeof left - at);
    assert(holds(&now));
    fill();
}

/* the flash refuses one operation: the change says so, the files stay, and it goes on without a restart */
static void refuse_each(const change *c)
{
    static uint8_t was[FFS_REGION];
    static files old;
    memcpy(was, chip, sizeof chip);
    old = now;
    do_it(c);
    for (long n = ops; n; n--) {
        int r;
        go_back(was, &old);
        refuse = n;
        run(c, 0, &r);
        refuse = 0;
        assert(r == PLAT_EIO && same(&now));
        fill();
    }
}

static void test_refused(void)
{
    for (size_t i = 0; i < sizeof changes / sizeof *changes; i++) {
        begin(0);
        refuse_each(&changes[i]);
    }
}

static void test_refused_full(void) /* the new file has begun here and moves */
{
    begin(0);
    while (!moves(&big))
        fill();
    refuse_each(&big);
}

/* the last byte can be used, and not one more */
static void test_limit(void)
{
    change c = { SAVE, "/a", NULL, FFS_CAPACITY - 12 - 2, 1 };
    int r;
    no_files();
    do_it(&c);
    c.size++;
    run(&c, 0, &r);
    assert(r == PLAT_ENOSPC && holds(&now));
}

/* any changes in any order, cut or not; a change that cannot fit says so and leaves the files */
static void test_any(void)
{
    static const char *names[] = { "/a", "/b", "/c.txt", "/d", "/d/e", "/d/f", "/d/g", "/d/g/h", "/long-name-0123456789" };
    static files next;
    static int seen[2][2];
    no_files();
    for (int i = 0; i < 6000; i++) {
        enum { N = sizeof names / sizeof *names };
        change c = { SAVE, names[rnd() % N], names[rnd() % N], 0, rnd() };
        c.what = "\0\0\0\0\1\2\2\3\4\4"[rnd() % 10];
        if (c.what == SAVE || c.what == GIVE_UP)
            c.size = rnd() % (rnd() % 6 ? rnd() % 4 ? 700 : 5000 : FFS_CAPACITY);
        file *f = find(&now, c.path), *to = find(&now, c.to);
        int dir = 0, inside = 0; /* is there a directory to put it in; is something in it */
        const char *put = c.what == MOVE ? c.to : c.path;
        for (int k = 0; k < now.n; k++) {
            size_t n = strlen(now.f[k].path);
            dir |= now.f[k].dir && !strncmp(put, now.f[k].path, n) && put[n] == '/' && !strchr(put + n + 1, '/');
            inside |= !strncmp(now.f[k].path, c.path, strlen(c.path)) && now.f[k].path[strlen(c.path)] == '/';
        }
        dir |= !strchr(put + 1, '/');
        if (c.what == REMOVE ? !f || inside : c.what == MOVE ? !f || !dir || f == to || f->dir || (to && to->dir)
                                            : !dir || (f && (f->dir || c.what == MKDIR)))
            continue;
        next = now;
        should(&next, &c);
        int fits = need(&next) <= FFS_CAPACITY, err;
        int went = run(&c, rnd() % 2 ? 1 + (long)(rnd() % (rnd() % 2 ? 12 : 120)) : 0, &err);
        assert(went || c.what == GIVE_UP || err == (fits ? PLAT_OK : PLAT_ENOSPC));
        if (went ? holds(&next) : err == PLAT_OK)
            now = next;
        assert(went || rnd() % 4 ? same(&now) : holds(&now));
        seen[went][fits]++;
    }
    assert(seen[0][0] > 10 && seen[0][1] > 1000 && seen[1][0] > 10 && seen[1][1] > 200);
}

int main(void)
{
    static void (*const tests[])(void) = { test_cheap, test_damaged, test_earlier_life, test_limit, test_refused, test_refused_full, test_cut_entry, test_cut_full, test_any };
    for (size_t i = 0; i < sizeof tests / sizeof *tests; i++)
        tests[i]();
    printf("files OK (%ld power cuts)\n", cuts);
}
