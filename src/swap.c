/* See swap.h. A sector changes places in three steps: program -> X, staged -> program,
 * X -> staged. A step's mark is written after it, and its source stays whole until the
 * next step, so a step cut short is simply done again. Afterwards the staged place holds
 * the old program, and the same steps with other marks bring it back. */
#include <string.h>

#include "swap.h"

#define MAGIC 0x31445055u /* "UPD1" */

/* flags, at the start of the marks; set = not 0xFF */
enum { F_TRIED, F_KEPT, F_BACK, F_OVER, F_SAID };
#define FORTH (SWAP_MARKS + 0x100) /* 3 marks per sector */
#define BACK (SWAP_MARKS + 0x800)

struct record {
    uint32_t magic, len, stage, crc_new, crc_old, check;
};

uint32_t swap_crc32(uint32_t crc, const uint8_t *p, size_t n)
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

static int set(const struct swap_flash *f, uint32_t at)
{
    return *f->read(at) != 0xFF;
}

static int flag(const struct swap_flash *f, int which)
{
    return set(f, SWAP_MARKS + (uint32_t)which);
}

/* Written again where it is set already: a mark cut short may read either way. */
static int mark(const struct swap_flash *f, uint32_t at)
{
    uint8_t page[SWAP_PAGE];
    memset(page, 0xFF, sizeof page);
    page[at % SWAP_PAGE] = 0;
    return f->program(at - at % SWAP_PAGE, page) || *f->read(at) ? -1 : 0;
}

static int raise_flag(const struct swap_flash *f, int which)
{
    return mark(f, SWAP_MARKS + (uint32_t)which);
}

static int load(const struct swap_flash *f, struct record *r)
{
    memcpy(r, f->read(SWAP_REC), sizeof *r);
    return r->magic == MAGIC && r->check == swap_crc32(0, (const uint8_t *)r, offsetof(struct record, check)) &&
           r->len && r->len <= PROG_END - PROG_AT;
}

static int store(const struct swap_flash *f, const struct record *r)
{
    uint8_t page[SWAP_PAGE];
    memset(page, 0xFF, sizeof page);
    memcpy(page, r, sizeof *r);
    return f->program(SWAP_REC, page) || memcmp(f->read(SWAP_REC), r, sizeof *r) ? -1 : 0;
}

static uint32_t crc_at(const struct swap_flash *f, uint32_t off, uint32_t len)
{
    return swap_crc32(0, f->read(off), len);
}

/* A step done again because its mark was cut short has its copy whole already. It must
 * not be erased then (the mark may read as set at the next start), only written over,
 * which also firms up bytes that were cut short. */
static int copy(const struct swap_flash *f, uint32_t to, uint32_t from)
{
    uint8_t page[SWAP_PAGE];
    if (memcmp(f->read(to), f->read(from), SWAP_SECTOR) && f->erase(to))
        return -1;
    for (uint32_t i = 0; i < SWAP_SECTOR; i += SWAP_PAGE) {
        memcpy(page, f->read(from + i), sizeof page);
        if (f->program(to + i, page))
            return -1;
    }
    return memcmp(f->read(to), f->read(from), SWAP_SECTOR) ? -1 : 0;
}

static int exchange(const struct swap_flash *f, const struct record *r, uint32_t marks)
{
    for (uint32_t i = 0; i * SWAP_SECTOR < r->len; i++) {
        uint32_t p = PROG_AT + i * SWAP_SECTOR, s = r->stage + i * SWAP_SECTOR, at = marks + 3 * i;
        int done = 3;
        while (done && !set(f, at + (uint32_t)done - 1))
            done--;
        if (done && mark(f, at + (uint32_t)done - 1))
            return -1;
        /* the same bytes: nothing to move. One mark only, the last: nobody reads X for it */
        if (!done && !memcmp(f->read(p), f->read(s), SWAP_SECTOR)) {
            if (mark(f, at + 2))
                return -1;
            continue;
        }
        if (done < 1 && (copy(f, SWAP_X, p) || mark(f, at)))
            return -1;
        if (done < 2 && (copy(f, p, s) || mark(f, at + 1)))
            return -1;
        if (done < 3 && (copy(f, s, SWAP_X) || mark(f, at + 2)))
            return -1;
    }
    return 0;
}

static int untouched(const struct swap_flash *f, const struct record *r)
{
    for (uint32_t i = 0; i * SWAP_SECTOR < r->len; i++)
        for (int k = 0; k < 3; k++)
            if (set(f, FORTH + 3 * i + (uint32_t)k))
                return 0;
    return 1;
}

int swap_request(const struct swap_flash *f, uint32_t stage, uint32_t len)
{
    struct record r = { MAGIC, len, stage, 0, 0, 0 };
    if (!len || len > PROG_END - PROG_AT || stage % SWAP_SECTOR)
        return -1;
    r.crc_new = crc_at(f, stage, len);
    r.crc_old = crc_at(f, PROG_AT, len);
    r.check = swap_crc32(0, (const uint8_t *)&r, offsetof(struct record, check));
    /* the record goes first: an old one must never be seen with fresh marks */
    if (f->erase(SWAP_REC) || f->erase(SWAP_MARKS))
        return -1;
    return store(f, &r);
}

int swap_boot(const struct swap_flash *f)
{
    struct record r;
    if (!load(f, &r) || flag(f, F_KEPT) || flag(f, F_OVER))
        return 0;
    if (!flag(f, F_BACK) && !flag(f, F_TRIED)) {
        if (untouched(f, &r)) {
            /* a computer may have put something else in since the record was written */
            if (crc_at(f, PROG_AT, r.len) != r.crc_old || crc_at(f, r.stage, r.len) != r.crc_new)
                return raise_flag(f, F_OVER);
            if (store(f, &r)) /* in case it was cut short and only just reads right */
                return -1;
        }
        return exchange(f, &r, FORTH) ? -1 : raise_flag(f, F_TRIED);
    }
    /* tried, and nobody said keep it: go back */
    if (!flag(f, F_BACK) && (crc_at(f, PROG_AT, r.len) != r.crc_new || crc_at(f, r.stage, r.len) != r.crc_old))
        return raise_flag(f, F_OVER);
    if (raise_flag(f, F_BACK) || exchange(f, &r, BACK))
        return -1;
    return raise_flag(f, F_OVER);
}

int swap_state(const struct swap_flash *f)
{
    struct record r;
    if (!load(f, &r) || flag(f, F_KEPT))
        return SWAP_NONE;
    if (flag(f, F_BACK))
        return flag(f, F_OVER) && !flag(f, F_SAID) ? SWAP_WENT_BACK : SWAP_NONE;
    return flag(f, F_TRIED) && !flag(f, F_OVER) ? SWAP_TRIAL : SWAP_NONE;
}

int swap_confirm(const struct swap_flash *f)
{
    return swap_state(f) == SWAP_TRIAL ? raise_flag(f, F_KEPT) : -1;
}

int swap_said(const struct swap_flash *f)
{
    return raise_flag(f, F_SAID);
}
