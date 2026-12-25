/* src/swap.c on a pretend NOR flash, with the power cut at every single erase and program,
 * and a second time while it repairs. The end must be the whole old or the whole new program. */
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "swap.h"

#define STAGE 0x101000u
#define SECTORS 3u /* the middle one is the same in both: skipped */
#define LEN (2 * SWAP_SECTOR + 700)

static uint8_t flash[0x400000], start[0x400000];
static uint8_t old_prog[SECTORS * SWAP_SECTOR], new_prog[SECTORS * SWAP_SECTOR];
static long ops, cut_at; /* cut_at: the power goes in this operation; 0: never */
/* a byte of a record or mark whose writing was cut can read either way until written again */
static int weak_cells;
static uint32_t weak_at;
static uint8_t weak_old, weak_new;
static jmp_buf off;

/* every place the code may touch */
static const struct { uint32_t at, n; } parts[] = {
    { PROG_AT, sizeof old_prog }, { STAGE, sizeof old_prog }, { SWAP_REC, 3 * SWAP_SECTOR },
};

static unsigned rnd(void)
{
    static unsigned x = 12345;
    x ^= x << 13;
    x ^= x >> 17;
    return x ^= x << 5;
}

static int inside(uint32_t at, uint32_t n)
{
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++)
        if (at >= parts[i].at && at + n <= parts[i].at + parts[i].n)
            return 1;
    return 0;
}

static const uint8_t *f_read(uint32_t at)
{
    return flash + at;
}

static int f_erase(uint32_t at)
{
    assert(at % SWAP_SECTOR == 0 && inside(at, SWAP_SECTOR));
    if (++ops == cut_at) { /* half erased: bits on their way to 1 */
        unsigned how = rnd() % 3;
        for (uint32_t i = 0; how && i < SWAP_SECTOR; i++)
            flash[at + i] |= how == 1 ? (uint8_t)rnd() : i < SWAP_SECTOR / 2 ? 0xFF : 0;
        longjmp(off, 1);
    }
    memset(flash + at, 0xFF, SWAP_SECTOR);
    if (weak_at >= at && weak_at < at + SWAP_SECTOR)
        weak_at = 0;
    return 0;
}

static int f_program(uint32_t at, const uint8_t *page)
{
    assert(at % SWAP_PAGE == 0 && inside(at, SWAP_PAGE));
    int cut = ++ops == cut_at;
    if (cut && weak_cells && (at == SWAP_REC || (at >= SWAP_MARKS && at < SWAP_X))) {
        for (uint32_t i = 0; i < SWAP_PAGE; i++) {
            uint8_t was = flash[at + i];
            if ((was & page[i]) != was && weak_at - at >= SWAP_PAGE) {
                weak_at = at + i;
                weak_old = was;
                weak_new = was & page[i];
            }
            flash[at + i] &= page[i];
        }
        longjmp(off, 1);
    }
    if (weak_at - at < SWAP_PAGE && page[weak_at - at] != 0xFF) {
        flash[weak_at] = weak_new;
        weak_at = 0;
    }
    unsigned how = cut ? rnd() % 3 : 0; /* 0 when cut: nothing was written */
    if (!cut || how)
        for (uint32_t i = 0; i < SWAP_PAGE; i++) /* NOR: bits only go from 1 to 0 */
            flash[at + i] &= how == 1 ? (uint8_t)(page[i] | rnd()) : how == 2 && i >= SWAP_PAGE / 2 ? 0xFF : page[i];
    if (cut)
        longjmp(off, 1);
    return 0;
}

static const struct swap_flash F = { f_read, f_erase, f_program };

static void keep(void)
{
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++)
        memcpy(start + parts[i].at, flash + parts[i].at, parts[i].n);
}

static void again(void)
{
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++)
        memcpy(flash + parts[i].at, start + parts[i].at, parts[i].n);
}

static int is(const uint8_t *prog)
{
    return !memcmp(flash + PROG_AT, prog, sizeof old_prog);
}

/* old program in place, new one staged */
static void staged(void)
{
    memset(flash, 0xFF, sizeof flash);
    memcpy(flash + PROG_AT, old_prog, sizeof old_prog);
    memcpy(flash + STAGE, new_prog, sizeof new_prog);
}

static void requested(void)
{
    staged();
    cut_at = 0;
    assert(!swap_request(&F, STAGE, LEN));
}

static void on_trial(void)
{
    requested();
    assert(!swap_boot(&F) && swap_state(&F) == SWAP_TRIAL && is(new_prog));
}

/* one start with the power cut at operation n; 1: it was cut */
static int boot_cut(long n)
{
    ops = 0;
    cut_at = n;
    if (setjmp(off))
        return 1;
    assert(!swap_boot(&F));
    return 0;
}

static void check_whole(void)
{
    int st = swap_state(&F);
    if (st == SWAP_TRIAL)
        assert(is(new_prog));
    else
        assert(is(old_prog));
}

/* from the state kept: every first cut, after each one every second cut, then power stays on */
static long every_cut(void)
{
    long runs = 0;
    for (long a = 1;; a++) {
        again();
        if (!boot_cut(a))
            return runs;
        for (long b = 1;; b++, runs++) {
            again();
            boot_cut(a);
            int cut = boot_cut(b);
            if (cut)
                assert(!boot_cut(0));
            check_whole();
            /* and nothing is left half done: once more changes only a trial, into the old one */
            assert(!boot_cut(0));
            check_whole();
            assert(!boot_cut(0) && is(old_prog) && swap_state(&F) != SWAP_TRIAL);
            if (!cut)
                break;
        }
    }
}

static void show(int written)
{
    if (weak_at)
        flash[weak_at] = written ? weak_new : weak_old;
}

/* a cut in a mark or the record; the next start reads it one way, is cut anywhere, the one
 * after reads it the other way */
static void weak_cuts(void)
{
    weak_cells = 1;
    for (long a = 1;; a++) {
        again();
        weak_at = 0;
        if (!boot_cut(a))
            break;
        if (!weak_at)
            continue;
        for (int first = 0; first < 2; first++)
            for (long b = 1;; b++) {
                again();
                weak_at = 0;
                boot_cut(a);
                show(first);
                int cut = boot_cut(b);
                if (cut) {
                    show(!first);
                    assert(!boot_cut(0));
                }
                check_whole();
                if (!cut)
                    break;
            }
    }
    weak_cells = 0;
    weak_at = 0;
}

int main(void)
{
    for (size_t i = 0; i < sizeof old_prog; i++) {
        old_prog[i] = (uint8_t)rnd();
        new_prog[i] = i / SWAP_SECTOR == 1 ? old_prog[i] : (uint8_t)rnd();
    }

    /* no record: a start changes nothing and costs no flash operation */
    staged();
    ops = 0;
    assert(!swap_boot(&F) && !ops && is(old_prog) && swap_state(&F) == SWAP_NONE);

    /* y: it stays */
    on_trial();
    assert(!swap_confirm(&F) && !swap_boot(&F) && is(new_prog) && swap_state(&F) == SWAP_NONE);

    /* n, power off or a hang: the next start brings the old one back, and says so once */
    on_trial();
    assert(!swap_boot(&F) && is(old_prog) && swap_state(&F) == SWAP_WENT_BACK);
    assert(!memcmp(flash + STAGE, new_prog, sizeof new_prog));
    assert(!swap_said(&F) && swap_state(&F) == SWAP_NONE);
    ops = 0;
    assert(!swap_boot(&F) && !ops);

    /* a computer installed another one during the trial: it is left alone */
    on_trial();
    flash[PROG_AT + 5] ^= 1;
    assert(!swap_boot(&F) && flash[PROG_AT + 5] == (new_prog[5] ^ 1) && swap_state(&F) == SWAP_NONE);

    /* something else got into the staged place before the restart: no swap */
    requested();
    flash[STAGE + SWAP_SECTOR * 2] ^= 1;
    assert(!swap_boot(&F) && is(old_prog) && swap_state(&F) == SWAP_NONE);

    requested();
    keep();
    long forth = every_cut();
    weak_cuts();

    on_trial();
    keep();
    long back = every_cut();
    weak_cuts();

    /* a cut while the request is written, over the record of an earlier, kept update */
    on_trial();
    assert(!swap_confirm(&F));
    memcpy(flash + STAGE, old_prog, sizeof old_prog); /* "new" is now the other one */
    keep();
    for (long a = 1;; a++) {
        again();
        ops = 0;
        cut_at = a;
        if (!setjmp(off)) {
            assert(!swap_request(&F, STAGE, LEN));
            break;
        }
        assert(!boot_cut(0));
        assert(swap_state(&F) == SWAP_TRIAL ? is(old_prog) : is(new_prog));
    }

    /* the record cut short: it reads right for one start, which is cut too, then wrong */
    weak_cells = 1;
    for (long b = 1, cut = 1; cut; b++) {
        again();
        weak_at = 0;
        ops = 0;
        cut_at = 3; /* two erases, then the record */
        if (!setjmp(off)) {
            swap_request(&F, STAGE, LEN);
            assert(!"the record was not cut");
        }
        assert(weak_at);
        show(1);
        cut = boot_cut(b);
        if (cut) {
            show(0);
            assert(!boot_cut(0));
        }
        assert(swap_state(&F) == SWAP_TRIAL ? is(old_prog) : is(new_prog));
    }

    printf("swap: ok (%ld + %ld pairs of power cuts)\n", forth, back);
    return 0;
}
