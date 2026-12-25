/* armbench on qemu's mps2-an505: code where it starts, data and stack in its second RAM. */
MEMORY { CODE (rx) : ORIGIN = 0x10000000, LENGTH = 4M
         RAM (rwx) : ORIGIN = 0x38000000, LENGTH = 2M }
ENTRY(reset)
SECTIONS {
    .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) } > CODE
    .ARM.exidx : { *(.ARM.exidx*) } > CODE
    .data : { . = ALIGN(8); data_start = .; *(.data*) . = ALIGN(8); data_end = .; } > RAM AT > CODE
    data_load = LOADADDR(.data);
    .bss : { . = ALIGN(8); bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); bss_end = .; end = .; } > RAM
    stack_top = ORIGIN(RAM) + LENGTH(RAM);
}
