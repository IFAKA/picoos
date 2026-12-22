#!/bin/sh
# findbench.sh [prove]: time of find (us, lower is better), or check that the answers did not change.
set -e
cd "$(dirname "$0")/.."
mkdir -p build
cc -std=c11 -O2 -Isrc -o build/findbench tests/findbench.c src/find.c
[ "$1" = prove ] || exec build/findbench
build/findbench out | diff tests/findbench.out -
build/findbench out >/dev/null && make -s check >/dev/null
