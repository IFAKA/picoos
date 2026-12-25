#!/bin/sh
# flashsize.sh: builds picoos alone for the board (in build/size) and prints where the program ends in flash, in bytes.
set -e
cd "$(dirname "$0")/.."
export PICO_SDK_PATH=${PICO_SDK_PATH:-$HOME/pico-sdk}
export PICO_TOOLCHAIN_PATH=${PICO_TOOLCHAIN_PATH:-$HOME/toolchains/arm-gnu-14.3/arm-gnu-toolchain-14.3.rel1-darwin-arm64-arm-none-eabi/bin}
export PICO_MBEDTLS_PATH=${PICO_MBEDTLS_PATH:-$HOME/.espressif/esp-idf/components/openthread/openthread/third_party/mbedtls/repo}
nl=$NL
for d in ../nl ../../../nl ../../../../nl; do
    [ -n "$nl" ] || [ ! -d $d ] || nl=$(cd $d && pwd)
done
out=${OUT:-build/size}
mkdir -p "$out"
{ cmake -S pico -B "$out" -G Ninja -DNL="$nl" -DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_FULLY_DISCONNECTED=ON &&
  nice -n 15 cmake --build "$out" -j4; } > "$out/flashsize.log" 2>&1 || { grep -E '(error|warning):|\*\*\*' "$out/flashsize.log" | head; exit 1; }
python3 pico/report.py "$out/picoos.elf" >&2
end=$("$PICO_TOOLCHAIN_PATH/arm-none-eabi-nm" "$out/picoos.elf" | awk '$3 == "__flash_binary_end" { print $1 }')
echo $((0x$end - 0x10000000))
