CC ?= cc
CFLAGS = -std=c11 -Wall -Wextra -Werror -Wframe-larger-than=1024 -O2
SAN = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
SRC = src/main.c src/shell.c src/edit.c src/fs.c src/term.c src/keys.c src/net.c src/plat_posix.c
HDR = src/os.h src/plat.h src/keys.h
OBJ = $(SRC:src/%.c=build/%.o)

all: picoos

picoos: $(OBJ)
	$(CC) -o $@ $(OBJ)

build/%.o: src/%.c $(HDR) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) -c -o $@ $<

# frame limit off: sanitizers inflate stack frames
build/picoos-asan: $(SRC) $(HDR) Makefile
	@mkdir -p build
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) -o $@ $(SRC)

run: picoos
	./picoos

# the real console, font and flash store over a fake screen and flash
SIM_SRC = src/shell.c src/edit.c src/fs.c src/term.c src/keys.c src/net.c src/console.c src/lcd.c src/flashfs.c tests/sim.c
build/sim/picoos-sim: $(SIM_SRC) $(HDR) src/console.h src/lcd.h src/flashfs.h src/font5x7.h Makefile
	@mkdir -p build/sim
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) -Isrc -o $@ $(SIM_SRC)

check: picoos build/picoos-asan build/sim/picoos-sim
	python3 tests/check.py ./picoos build/picoos-asan
	python3 tests/sim.py build/sim/picoos-sim

PICO_SDK_PATH ?= $(HOME)/pico-sdk
PICO_TC ?= $(HOME)/toolchains/arm-gnu-14.3/arm-gnu-toolchain-14.3.rel1-darwin-arm64-arm-none-eabi/bin
# TLS for the video player: a local copy of mbedTLS 3.6 (the SDK submodule is not checked out)
PICO_MBEDTLS_PATH ?= $(HOME)/.espressif/esp-idf/components/openthread/openthread/third_party/mbedtls/repo
pico:
	PICO_SDK_PATH=$(PICO_SDK_PATH) PICO_TOOLCHAIN_PATH=$(PICO_TC) PICO_MBEDTLS_PATH=$(PICO_MBEDTLS_PATH) cmake -S video -B build/video -G Ninja \
		-DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_FULLY_DISCONNECTED=ON
	cmake --build build/video
	PICO_SDK_PATH=$(PICO_SDK_PATH) PICO_TOOLCHAIN_PATH=$(PICO_TC) cmake -S pico -B build/pico -G Ninja \
		-DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_FULLY_DISCONNECTED=ON
	cmake --build build/pico
	python3 pico/report.py build/pico/picoos.elf

clean:
	rm -rf build picoos

.PHONY: all run check clean pico
