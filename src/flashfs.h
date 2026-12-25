/* plat.h file functions on raw NOR flash, as two alternating snapshots.
 *
 * A slot holds the whole file system: a header page, all file data, then the
 * directory. A change streams a new snapshot into the other slot and programs
 * its header (sequence + CRCs) last, so power loss at any moment leaves the
 * previous snapshot. RAM: one 256-byte page; reads come from mapped flash.
 *
 * Limits: everything (data + 12 bytes + path per entry) fits in one slot; one
 * file open for writing at a time; every change rewrites all data. */
#ifndef FLASHFS_H
#define FLASHFS_H

#include <stdint.h>

#define FFS_SLOT (1024u * 1024u)
/* where the second of the old 512 KB slots sat; the first one is where slot 1 is now */
#define FFS_OLD_SLOT1 (FFS_SLOT + FFS_SLOT / 2)
#define FFS_SIZE (2u * FFS_SLOT)
#define FFS_SECTOR 4096u
#define FFS_PAGE 256u
#define FFS_CAPACITY (FFS_SLOT - FFS_PAGE)

/* one more sector after the slots holds the plat_net_save record */
#define FFS_NET FFS_SIZE
#define FFS_REGION (FFS_SIZE + FFS_SECTOR)

/* the flash region, FFS_REGION bytes; offsets are relative to it */
const uint8_t *flash_base(void); /* memory mapped */
int flash_erase(uint32_t off);   /* one sector; 0 on success */
int flash_program(uint32_t off, const uint8_t *page); /* one page from RAM */

void flashfs_mount(void);
int flashfs_spare(void); /* the slot the next save writes */

#endif
