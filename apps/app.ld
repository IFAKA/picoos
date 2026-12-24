/* An app that runs inside picoos. The addresses are GUEST_AT and GUEST_RAM in src/core.h; the browser
   gives its own slot with -Wl,--defsym,SLOT=...,--defsym,SLOT_SIZE=... */
MEMORY { FLASH (rx) : ORIGIN = DEFINED(SLOT) ? SLOT : 0x100FA000, LENGTH = DEFINED(SLOT_SIZE) ? SLOT_SIZE : 24K
         RAM (rwx) : ORIGIN = 0x20040000, LENGTH = 256K }
ENTRY(app_head)
SECTIONS {
    .text : { KEEP(*(.head)) *(.text*) *(.rodata*) . = ALIGN(4); } > FLASH
    .data : { app_data = .; *(.data*) . = ALIGN(4); app_data_end = .; } > RAM AT > FLASH
    app_data_from = LOADADDR(.data);
    .bss (NOLOAD) : { app_bss = .; *(.bss*) *(COMMON) . = ALIGN(4); app_bss_end = .; } > RAM
    /DISCARD/ : { *(.ARM.exidx*) *(.comment) }
}
