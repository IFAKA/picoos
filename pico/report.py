#!/usr/bin/env python3
"""RAM and flash of the ARM ELF; fails if the program reaches the file area. Usage: report.py ELF"""
import struct, sys

FS_START = 0x10200000
data = open(sys.argv[1], "rb").read()
shoff = struct.unpack_from("<I", data, 32)[0]
shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 46)
sections = [struct.unpack_from("<10I", data, shoff + i * shentsize) for i in range(shnum)]
names = sections[shstrndx][4]
phoff = struct.unpack_from("<I", data, 28)[0]
phentsize, phnum = struct.unpack_from("<HH", data, 42)
ram, parts = 0, []
for s in sections:
    name = data[names + s[0]:data.index(b"\0", names + s[0])].decode()
    flags, addr, size = s[2], s[3], s[5]
    if flags & 2 and 0x20000000 <= addr < 0x20082000 and size:
        ram += size
        parts.append("%s %d" % (name, size))
flash_end = 0
for i in range(phnum):
    kind, _, _, paddr, filesz = struct.unpack_from("<5I", data, phoff + i * phentsize)
    if kind == 1 and filesz and 0x10000000 <= paddr < 0x11000000:
        flash_end = max(flash_end, paddr + filesz)
print("RAM (data+bss+heap min+stacks): %d of %d bytes (%.1f KB of 520 KB)" % (ram, 520 * 1024, ram / 1024))
print("  " + ", ".join(parts))
print("flash: program %d bytes; files 1 MB at 2 MB (512 KB usable), Wi-Fi record 4 KB at 3 MB" % (flash_end - 0x10000000))
sys.exit("the program reaches the link for the video player" if flash_end > 0x101FE000 else 0)
