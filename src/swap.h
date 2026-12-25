/* swap.c: a new picoos takes the place of the old one, safe against a power cut at any moment.
 * Pure C over three flash functions, so the same file runs in stage0 (pico/stage0), in picoos
 * and in a test with a pretend flash (tests/swap.c). Offsets count from the start of flash. */
#ifndef PICOOS_SWAP_H
#define PICOOS_SWAP_H
#include <stddef.h>
#include <stdint.h>

#define SWAP_SECTOR 4096u
#define SWAP_PAGE 256u
#define PROG_AT 0x1000u      /* picoos starts here; stage0 has the sector before it */
#define PROG_END 0x0C0000u   /* the Wi-Fi firmware: never rewritten */
#define SWAP_REC 0x308000u   /* what is to be swapped */
#define SWAP_MARKS 0x309000u /* one byte per finished step, 0xFF -> 0x00 */
#define SWAP_X 0x30A000u     /* holds one sector while it changes places */

struct swap_flash {
    const uint8_t *(*read)(uint32_t off); /* memory mapped */
    int (*erase)(uint32_t off);           /* one sector; 0: done */
    int (*program)(uint32_t off, const uint8_t *page); /* one page, from RAM; 0: done */
};

enum { SWAP_NONE, SWAP_TRIAL, SWAP_WENT_BACK };

uint32_t swap_crc32(uint32_t crc, const uint8_t *p, size_t n);
/* picoos: len bytes of a new program lie at stage; swap them in at the next start. 0: noted */
int swap_request(const struct swap_flash *f, uint32_t stage, uint32_t len);
/* stage0, at every start: does or finishes what is to do. -1: the flash failed, call again */
int swap_boot(const struct swap_flash *f);
/* picoos: SWAP_TRIAL: ask whether to keep it; SWAP_WENT_BACK: say so once */
int swap_state(const struct swap_flash *f);
int swap_confirm(const struct swap_flash *f); /* the new one stays */
int swap_said(const struct swap_flash *f);    /* "it went back" was shown */

#endif
