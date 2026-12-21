CC ?= cc
CFLAGS = -std=c11 -Wall -Wextra -Werror -Wframe-larger-than=1024 -O2
SAN = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
SRC = src/main.c src/shell.c src/edit.c src/fs.c src/term.c src/keys.c src/net.c src/ssh.c src/plat_posix.c
HDR = src/os.h src/plat.h src/keys.h
OBJ = $(SRC:src/%.c=build/%.o)

# TLS for ssh: a local copy of mbedTLS 3.6 (the SDK submodule is not checked out)
PICO_MBEDTLS_PATH ?= $(HOME)/.espressif/esp-idf/components/openthread/openthread/third_party/mbedtls/repo
MBED = aes bignum bignum_core constant_time ecp ecp_curves ecdsa sha256 asn1parse asn1write platform platform_util
MBEDLIB = build/mbed/libmbed.a
CPPFLAGS += -Isrc -I$(PICO_MBEDTLS_PATH)/include -DMBEDTLS_CONFIG_FILE='"ssh_mbedtls.h"'

all: picoos

$(MBEDLIB): src/ssh_mbedtls.h
	@mkdir -p build/mbed
	for f in $(MBED); do $(CC) -O2 $(CPPFLAGS) -c -o build/mbed/$$f.o $(PICO_MBEDTLS_PATH)/library/$$f.c || exit 1; done
	ar rcs $@ build/mbed/*.o

picoos: $(OBJ) $(MBEDLIB)
	$(CC) -o $@ $(OBJ) $(MBEDLIB)

build/%.o: src/%.c $(HDR) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

# frame limit off: sanitizers inflate stack frames
build/picoos-asan: $(SRC) $(HDR) $(MBEDLIB) Makefile
	@mkdir -p build
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) $(CPPFLAGS) -o $@ $(SRC) $(MBEDLIB)

run: picoos
	./picoos

# the real console, font and flash store over a fake screen and flash
SIM_SRC = src/shell.c src/edit.c src/fs.c src/term.c src/keys.c src/net.c src/ssh.c src/console.c src/lcd.c src/flashfs.c tests/sim.c
build/sim/picoos-sim: $(SIM_SRC) $(HDR) src/console.h src/lcd.h src/flashfs.h src/font5x7.h $(MBEDLIB) Makefile
	@mkdir -p build/sim
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) $(CPPFLAGS) -o $@ $(SIM_SRC) $(MBEDLIB)

check: picoos build/picoos-asan build/sim/picoos-sim
	python3 tests/check.py ./picoos build/picoos-asan
	python3 tests/sim.py build/sim/picoos-sim

YT ?= ../yt # the player: github.com/IFAKA/pico-yt
PICO_SDK_PATH ?= $(HOME)/pico-sdk
PICO_TC ?= $(HOME)/toolchains/arm-gnu-14.3/arm-gnu-toolchain-14.3.rel1-darwin-arm64-arm-none-eabi/bin
pico:
	PICO_SDK_PATH=$(PICO_SDK_PATH) PICO_TOOLCHAIN_PATH=$(PICO_TC) PICO_MBEDTLS_PATH=$(PICO_MBEDTLS_PATH) cmake -S $(YT) -B $(YT)/build -G Ninja \
		-DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_FULLY_DISCONNECTED=ON
	cmake --build $(YT)/build
	PICO_SDK_PATH=$(PICO_SDK_PATH) PICO_TOOLCHAIN_PATH=$(PICO_TC) PICO_MBEDTLS_PATH=$(PICO_MBEDTLS_PATH) cmake -S pico -B build/pico -G Ninja \
		-DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_FULLY_DISCONNECTED=ON
	PICO_MBEDTLS_PATH=$(PICO_MBEDTLS_PATH) cmake --build build/pico
	python3 pico/report.py build/pico/picoos.elf

clean:
	rm -rf build picoos

.PHONY: all run check clean pico
