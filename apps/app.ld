/* An app that runs inside picoos. Code marked .time_critical is copied to RAM with the data.
   The addresses are GUEST_AT and GUEST_RAM in src/core.h; the browser
   gives its own slot with -Wl,--defsym,SLOT=...,--defsym,SLOT_SIZE=... */
MEMORY { FLASH (rx) : ORIGIN = DEFINED(SLOT) ? SLOT : 0x100FA000, LENGTH = DEFINED(SLOT_SIZE) ? SLOT_SIZE : 24K
         /* the video starts lower and takes more: -Wl,--defsym,RAM_AT=... (GUEST_RAM_LOW at the lowest) */
         RAM (rwx) : ORIGIN = DEFINED(RAM_AT) ? RAM_AT : 0x20040000, LENGTH = DEFINED(RAM_AT) ? 0x20080000 - RAM_AT : 256K }
ENTRY(app_head)
SECTIONS {
    .text : { KEEP(*(.head)) *(.text*) *(.rodata*) . = ALIGN(4); } > FLASH
    .data : { app_data = .; *(.time_critical*) *(.data*) . = ALIGN(4); app_data_end = .; } > RAM AT > FLASH
    app_data_from = LOADADDR(.data);
    .bss (NOLOAD) : { app_bss = .; *(.bss*) *(COMMON) . = ALIGN(4); app_bss_end = .; } > RAM
    /DISCARD/ : { *(.ARM.exidx*) *(.comment) }
}
