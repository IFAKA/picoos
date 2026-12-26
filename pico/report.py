#!/usr/bin/env python3
"""RAM and flash of the ARM ELF; fails if the program reaches the app slot, does not start behind
stage0, or stage0.elf next to it does not fit before it. Usage: report.py ELF"""
import os, struct, sys

APP_START = 0x100FA000 # GUEST_AT in src/core.h
PROG_START = 0x10001000 # PROG_AT in src/swap.h; stage0 has what is before


def flash_span(elf):
    """First and one past the last byte of flash the ELF file fills."""
    at = struct.unpack_from("<I", elf, 28)[0]
    size, count = struct.unpack_from("<HH", elf, 42)
    spans = []
    for i in range(count):
        kind, _, _, paddr, filesz = struct.unpack_from("<5I", elf, at + i * size)
        if kind == 1 and filesz and 0x10000000 <= paddr < 0x11000000:
            spans.append((paddr, paddr + filesz))
    return min(s[0] for s in spans), max(s[1] for s in spans)

def symbol(name):
    for s in sections:
        if s[1] == 2:  # the symbol table; its link is the string table
            text = sections[s[6]][4]
            for at in range(s[4], s[4] + s[5], 16):
                n, value = struct.unpack_from("<II", data, at)
                if data[text + n:data.index(b"\0", text + n)] == name:
                    return value


data = open(sys.argv[1], "rb").read()
shoff = struct.unpack_from("<I", data, 32)[0]
shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 46)
sections = [struct.unpack_from("<10I", data, shoff + i * shentsize) for i in range(shnum)]
names = sections[shstrndx][4]
ram, parts = 0, []
for s in sections:
    name = data[names + s[0]:data.index(b"\0", names + s[0])].decode()
    flags, addr, size = s[2], s[3], s[5]
    if flags & 2 and 0x20000000 <= addr < 0x20082000 and size:
        ram += size
        parts.append("%s %d" % (name, size))
flash_start, flash_end = flash_span(data)
with open(os.path.join(os.path.dirname(sys.argv[1]), "stage0.elf"), "rb") as f:
    stage0 = f.read()
stage0_start, stage0_end = flash_span(stage0)
print("RAM (data+bss+heap min+stacks): %d of %d bytes (%.1f KB of 520 KB)" % (ram, 520 * 1024, ram / 1024))
print("  " + ", ".join(parts))
print("flash: stage0 %d of 4096 bytes, program %d bytes; files 2 MB at 1 MB (1 MB usable), Wi-Fi record 4 KB at 3 MB" % (stage0_end - stage0_start, flash_end - 0x10000000))
# `play`'s decoder needs 115392 bytes for a real 144p video: its own 56 KB (ARENA, the player's play.c) and what picoos lends
lent = symbol(b"__lend_end__") - symbol(b"__lend_start__")
print("lent to apps: %d bytes" % lent)
if lent < 115392 - 56 * 1024:
    sys.exit("picoos lends too little: `play` would say \"not enough memory\" on real videos")
if any(p.startswith(".scratch_x ") for p in parts): # the 4 KB stack runs on into this empty bank (ask > web > TLS)
    sys.exit("something is in scratch X: the stack needs it")
if b"__pre_init_runtime_init_post_clock_resets" in stage0 and b"__pre_init_runtime_init_clocks" not in stage0:
    sys.exit("stage0 waits for parts whose clocks it never starts: the Pico would hang at every start")
if stage0_start != 0x10000000 or stage0_end > PROG_START or flash_start != PROG_START:
    sys.exit("stage0 and picoos are not where src/swap.h says")
sys.exit("the program reaches the app at 0xFA000" if flash_end > APP_START else 0)
