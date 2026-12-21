# picoos
Small text-only computer OS for the Raspberry Pi Pico 2 W (RP2350, 520 KB RAM, no MMU): shell, files,
editor. No window manager. Today it runs in a macOS terminal; the Pico port comes later.

Run: `make run` (files live in `./disk`, or `./picoos --root DIR`). Check: `make check` (< 20 s).

Code: `src/plat.h` is the only door to the machine; `src/plat_posix.c` is the only file with POSIX headers.
No heap and no host headers elsewhere, buffers are static, stack frames stay under 1 KB.

## Perf plan
RAM budget: 200 KB static for the OS, of the Pico's 520 KB (the rest is for stacks, screen, USB, WiFi).
Guard: `tests/check.py` sums data + bss of the OS object files (not `plat_posix.o`), fails above 200 KB,
and fails if `mem` disagrees with that sum. `-Wframe-larger-than=1024` guards the stack.
Largest buffer: the 64 KB editor file buffer.

## Checklist
- [x] 1 shell + files + editor (host)
- [ ] 2 own small Claude agent
- [ ] 3 Telegram, then Teams
- [ ] Pico port: screen (HDMI text), keyboard (USB), storage (flash/SD) as `src/plat_pico.c`
