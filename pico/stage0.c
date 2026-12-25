/* The first 4 KB of flash, never rewritten by an update: it runs from RAM at every start,
 * swaps a new picoos in or an old one back if src/swap.c says so, and starts picoos. */
#include "hardware/flash.h"
#include "hardware/structs/scb.h"
#include "pico/stdlib.h"

#include "swap.h"

static const uint8_t *flash_at(uint32_t off)
{
    return (const uint8_t *)(XIP_BASE + off);
}

/* swap.c reads back what these did */
static int erase(uint32_t off)
{
    flash_range_erase(off, SWAP_SECTOR);
    return 0;
}

static int program(uint32_t off, const uint8_t *page)
{
    flash_range_program(off, page, SWAP_PAGE);
    return 0;
}

int main(void)
{
    static const struct swap_flash flash = { flash_at, erase, program };
    while (swap_boot(&flash))
        ;
    const uint32_t *v = (const uint32_t *)flash_at(PROG_AT);
    scb_hw->vtor = XIP_BASE + PROG_AT;
    __asm volatile("msr msplim, %0\n msr msp, %1\n bx %2" :: "r"(0), "r"(v[0]), "r"(v[1]));
    __builtin_unreachable();
}
