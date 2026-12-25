#!/bin/sh
# armbench.sh: instructions for each scene on a Cortex-M33 (qemu); the last line is JSON. Lower is better.
# The levels are those of pico/hot.txt. ALL=-O3 builds everything so; HOT=FILE takes another list.
# `armbench.sh check` fails when a scene is more than 5% slower than with everything at -O3.
set -e
cd "$(dirname "$0")/.."
bin=${PICO_TOOLCHAIN_PATH:-$HOME/toolchains/arm-gnu-14.3/arm-gnu-toolchain-14.3.rel1-darwin-arm64-arm-none-eabi/bin}
tls=${PICO_MBEDTLS_PATH:-$HOME/.espressif/esp-idf/components/openthread/openthread/third_party/mbedtls/repo}
out=${OUT:-build/armbench}
hot=${HOT:-pico/hot.txt}
mkdir -p "$out"
rm -f "$out"/*.o "$out/armbench.elf"
if [ "$1" = check ]; then
    all=$(ALL=-O3 OUT="$out/o3" sh tests/armbench.sh | tail -1)
    now=$(OUT="$out/now" sh tests/armbench.sh | tail -1)
    exec python3 -c 'import json, sys
a, b = [json.loads(s)["scenes"] for s in sys.argv[1:]]
slow = {k: "%+.1f%%" % (100 * b[k] / a[k] - 100) for k in a if b[k] > 1.05 * a[k]}
print("armbench:", "slower than -O3: %s" % slow if slow else "ok")
sys.exit(1 if slow else 0)' "$all" "$now"
fi

level() { # FILE
    if [ -n "$ALL" ]; then echo "$ALL"; return; fi
    awk -v f="$1" '$1 == "*" { all = $2 } $1 == f { one = $2 } END { print one ? one : all }' "$hot"
}

python3 - "$out/page.h" <<'PY'
import gzip, random, sys
r = random.Random(1)
words = "the of pico screen keyboard files small text page link &amp; &eacute; caf\u00e9 2026 wire".split()
def text(n): return " ".join(r.choice(words) for _ in range(n))
html = "<!DOCTYPE html><html><head><title>Bench</title><style>p{margin:0}</style></head><body>\n"
i = 0
while len(html.encode()) < 24000:
    i += 1
    html += '<h2>%s</h2>\n<p class="c%d">%s <a href="/a/%d?x=%d">%s</a> %s.</p>\n' % (text(3), i, text(20), i, i * 7, text(2), text(15))
    html += "<ul><li>%s</li><li><b>%s</b></li></ul>\n<script>var x=%d;</script>\n" % (text(6), text(4), i)
raw = (html + "</body></html>\n").encode()
packed = gzip.compress(raw, 9, mtime=0)
with open(sys.argv[1], "w") as f:
    f.write("static const char page_html[] = {%s,0};\n" % ",".join("(char)%d" % b for b in raw))
    f.write("static const unsigned char page_gz[] = {%s};\n" % ",".join(str(b) for b in packed))
PY

printf '#include <stdint.h>\n#include "flashfs.c"\nuint32_t bench_crc32(const uint8_t *p, size_t n) { return crc32(0, p, n); }\n' > "$out/crc.c"

: > "$out/cmds"
one() { # SOURCE NAME-IN-HOT-LIST
    o="$out/$(basename "$1" .c).o"
    echo "$(level "$2") -o $o $1" >> "$out/cmds"
}
one tests/armbench.c armbench.c
one "$out/crc.c" flashfs.c
for f in console lcd term web http find inflate; do one src/$f.c $f.c; done
for f in aes bignum bignum_core constant_time ecp ecp_curves ecdsa sha256 sha512 asn1parse asn1write platform \
         platform_util md rsa rsa_alt_helpers oid cipher cipher_wrap gcm; do one "$tls/library/$f.c" $f.c; done

cpu="-mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp -mcmse"
# the flags of the board's build (pico/CMakeLists.txt), but for the level
xargs -n4 -P4 sh -c '"$0/arm-none-eabi-gcc" $1 -std=gnu11 -DNDEBUG -ffunction-sections -fdata-sections \
    -DMBEDTLS_CONFIG_FILE="\"ssh_mbedtls.h\"" -Isrc -Ipico -I"$2/include" -I"$3" -c "$4" "$5" "$6" "$7"' \
    "$bin" "$cpu" "$tls" "$out" < "$out/cmds"
"$bin/arm-none-eabi-objcopy" --weaken "$out/crc.o" # flashfs.c also has files; those of armbench.c stand
"$bin/arm-none-eabi-gcc" $cpu -nostartfiles --specs=nosys.specs -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
    -T tests/armbench.ld "$out"/*.o -o "$out/armbench.elf" 2> "$out/link.log" || { cat "$out/link.log"; exit 1; }
qemu-system-arm -M mps2-an505 -cpu cortex-m33 -icount shift=0 -nographic -semihosting -monitor none -serial none \
    -kernel "$out/armbench.elf" 2>&1
