#!/usr/bin/env python3
"""The files `update` fetches: a 256-byte header (struct head in src/update.c) and the program's bytes.
Usage: update_files.py OUTDIR picoos.elf [player.elf] [browser.elf]; a missing player or browser is left out."""
import hashlib, os, struct, subprocess, sys

XIP, FW_AT = 0x10000000, 0x100C0000
# kind, where it starts, where its room ends
PROGRAMS = {"picoos": (0, 0x10001000, FW_AT), "player": (1, 0x10310000, 0x103A8000), "browser": (2, 0x103A8000, 0x103E0000)}


def pack(kind, version, program, fw, load):
    head = struct.pack("<8sII32s32sII32s104x", b"PICOUPD1", kind, len(program), version.encode()[:31],
                       hashlib.sha256(program).digest(), len(fw), load, hashlib.sha256(fw).digest())
    return head + hashlib.sha256(head).digest() + program


def flash_bytes(elf, start, end):
    """What an ELF file puts into flash between start and end, from start on."""
    d = open(elf, "rb").read()
    phoff, size, count = struct.unpack_from("<I", d, 28)[0], *struct.unpack_from("<HH", d, 42)
    out = bytearray()
    for i in range(count):
        kind, offset, _, at, n = struct.unpack_from("<IIIII", d, phoff + i * size)
        if kind != 1 or not n or not start <= at < end:
            continue
        if at + n > end:
            sys.exit("%s does not fit its place" % elf)
        out += bytes(max(0, at - start + n - len(out)))
        out[at - start:at - start + n] = d[offset:offset + n]
    return bytes(out)


def main():
    out, elfs = sys.argv[1], sys.argv[2:]
    version = subprocess.run(["git", "log", "-1", "--date=format:%Y-%m-%d", "--format=%cd %h"],
                             capture_output=True, text=True, check=True).stdout.strip()
    fw = flash_bytes(elfs[0], FW_AT, XIP + 0x100000)
    os.makedirs(out, exist_ok=True)
    for name, elf in zip(PROGRAMS, elfs):
        if name != "picoos" and not os.path.exists(elf):
            print("%s: not built, left out" % name)
            continue
        kind, start, end = PROGRAMS[name]
        program = flash_bytes(elf, start, end)
        if not program or not fw:
            sys.exit("%s: nothing at %#x" % (elf, start))
        with open(os.path.join(out, name + ".bin"), "wb") as f:
            f.write(pack(kind, version, program, fw, start))
        print("%s.bin: %d bytes, %s" % (name, len(program), version))


if __name__ == "__main__":
    main()
