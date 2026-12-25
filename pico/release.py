#!/usr/bin/env python3
"""Joins the UF2 files of stage0, picoos, the player and the browser into one to drag onto the board.
It also empties the update record, so that nothing from before is swapped into the new programs.
Usage: release.py OUT.uf2 stage0.uf2 picoos.uf2 player.uf2 browser.uf2"""
import struct, sys

ABSOLUTE = 0xE48BFF57  # the one block the SDK adds for the RP2350-E10 erratum: kept once, from the first file
head, blocks = [], {}
for n, name in enumerate(sys.argv[2:]):
    data = open(name, "rb").read()
    for i in range(0, len(data), 512):
        block = data[i:i + 512]
        addr, family = struct.unpack_from("<I", block, 12)[0], struct.unpack_from("<I", block, 28)[0]
        if family == ABSOLUTE:
            if n == 0:
                head.append(block)
        elif blocks.setdefault(addr, block)[32:288] != block[32:288]:
            sys.exit("%s: two programs want address %#x" % (name, addr))
some = next(iter(blocks.values()))
for addr in range(0x10308000, 0x10309000, 256):  # SWAP_REC in src/swap.h
    blocks[addr] = some[:12] + struct.pack("<II", addr, 256) + some[20:32] + b"\xff" * 256 + bytes(220) + some[508:]
with open(sys.argv[1], "wb") as out:
    out.write(b"".join(head))
    for i, addr in enumerate(sorted(blocks)):
        block = blocks[addr]
        out.write(block[:20] + struct.pack("<II", i, len(blocks)) + block[28:])
print("%s: %d KB" % (sys.argv[1], (len(head) + len(blocks)) * 512 // 1024))
