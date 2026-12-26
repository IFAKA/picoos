CC ?= cc
# the sentence -> action part is the sibling repo ../nl (like ../yt)
# ../nl next to os, or from a lane in .lanes/os/X or .claude/worktrees/X
NL ?= $(firstword $(wildcard ../nl ../../../nl ../../../../nl))
NL_SRC = $(NL)/src/nl.c $(NL)/src/tinycue.c $(NL)/src/model_data.c
NL_OBJ = build/nl.o build/tinycue.o build/model_data.o
CFLAGS = -std=c11 -Wall -Wextra -Werror -Wframe-larger-than=1024 -O2
SAN = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
SRC = src/main.c src/shell.c src/edit.c src/fs.c src/term.c src/keys.c src/net.c src/ssh.c src/clock.c src/lang.c src/web.c src/http.c src/pipe.c src/ask.c src/link.c src/roots.c src/mail.c src/tg.c src/inflate.c src/find.c src/hints.c src/share.c src/swap.c src/update.c src/plat_posix.c
HDR = src/os.h src/swap.h src/update.h src/plat.h src/keys.h src/glyphs.h $(NL)/src/nl.h src/link.h src/http.h src/tg_table.h
OBJ = $(SRC:src/%.c=build/%.o) $(NL_OBJ)

# TLS for ssh and https: the unpacked release of Mbed TLS 4.1; which parts: pico/mbedtls.txt
PICO_MBEDTLS_PATH ?= $(HOME)/toolchains/mbedtls-4.1.2
TLS := $(shell grep '^[a-z]' pico/mbedtls.txt)
MBEDLIB = build/tls/libmbed.a
CPPFLAGS += -Isrc -I$(NL)/src $(patsubst %/,-I$(PICO_MBEDTLS_PATH)/%,$(filter %/,$(TLS))) -DMBEDTLS_DECLARE_PRIVATE_IDENTIFIERS= \
            -DMBEDTLS_CONFIG_FILE='"ssh_mbedtls.h"' -DTF_PSA_CRYPTO_CONFIG_FILE='"ssh_mbedtls.h"'

all: picoos-mac

$(MBEDLIB): src/ssh_mbedtls.h pico/mbedtls.txt Makefile
	@mkdir -p build/tls
	for f in $(filter %.c,$(TLS)); do $(CC) -O2 $(CPPFLAGS) -c -o build/tls/$$(basename $$f .c).o $(PICO_MBEDTLS_PATH)/$$f || exit 1; done
	ar rcs $@ $(patsubst %.c,build/tls/%.o,$(notdir $(filter %.c,$(TLS))))

picoos-mac: $(OBJ) $(MBEDLIB)
	$(CC) -o $@ $(OBJ) $(MBEDLIB) -lm

build/%.o: src/%.c $(HDR) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

build/%.o: $(NL)/src/%.c $(HDR) Makefile
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

# frame limit off: sanitizers inflate stack frames
build/picoos-asan: $(SRC) $(NL_SRC) $(HDR) $(MBEDLIB) Makefile
	@mkdir -p build
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) $(CPPFLAGS) -DASK_TEST -o $@ $(SRC) $(NL_SRC) $(MBEDLIB) -lm

run: picoos-mac
	./picoos-mac

# the real console, font and flash store over a fake screen and flash
SIM_SRC = $(NL_SRC) src/shell.c src/edit.c src/fs.c src/term.c src/keys.c src/net.c src/ssh.c src/clock.c src/lang.c src/web.c src/http.c src/pipe.c src/ask.c src/link.c src/roots.c src/mail.c src/tg.c src/inflate.c src/find.c src/hints.c src/share.c src/swap.c src/update.c src/console.c src/lcd.c src/flashfs.c src/core.c apps/hello/hello.c tests/sim.c
build/sim/picoos-sim: $(SIM_SRC) $(HDR) src/core.h src/console.h src/lcd.h src/flashfs.h src/font5x7.h $(MBEDLIB) Makefile
	@mkdir -p build/sim
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) $(CPPFLAGS) -o $@ $(SIM_SRC) $(MBEDLIB) -lm

# the same with real keys and TCP to this Mac, for the user journeys (tests/e2e.py, not part of `check`)
build/sim/picoos-e2e: $(SIM_SRC) $(HDR) src/core.h src/console.h src/lcd.h src/flashfs.h src/font5x7.h $(MBEDLIB) Makefile
	@mkdir -p build/sim
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) $(CPPFLAGS) -DSIM_NET -DASK_TEST -o $@ $(SIM_SRC) $(MBEDLIB) -lm

e2e: build/sim/picoos-e2e
	python3 tests/e2e.py build/sim/picoos-e2e $(J)

build/ytlink-test: tests/ytlink.c src/ytlink.h Makefile
	@mkdir -p build
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) -Isrc -o $@ tests/ytlink.c

build/hidkeys-test: tests/hidkeys.c src/hidkeys.c src/hidkeys.h src/keys.c src/plat.h Makefile
	@mkdir -p build
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) -Isrc -o $@ tests/hidkeys.c src/hidkeys.c src/keys.c

# a new picoos swapped in, with the power cut at every flash operation
build/flashfs-test: tests/flashfs.c src/flashfs.c src/fs.c src/flashfs.h src/os.h src/plat.h Makefile
	@mkdir -p build
	$(CC) $(filter-out -Wframe-larger-than=%,$(CFLAGS)) $(SAN) -O2 -Isrc -DFFS_SLOT=16384u -o $@ tests/flashfs.c src/flashfs.c src/fs.c

build/swap-test: tests/swap.c src/swap.c src/swap.h Makefile
	@mkdir -p build
	$(CC) $(filter-out -Wframe-larger-than=%,$(CFLAGS)) $(SAN) -O2 -Isrc -o $@ tests/swap.c src/swap.c

# the SBC encoder that comes with BTstack (the SDK's Bluetooth library); not ours, so its warnings are not either
SBC ?= $(HOME)/pico-sdk/lib/btstack/3rd-party/bluedroid/encoder
build/sound-test: tests/sound.c src/sound.c src/sound.h src/sbcring.h Makefile
	@mkdir -p build/sbc
	for f in $(SBC)/srce/*.c; do $(CC) -O1 -w -I$(SBC)/include -c -o build/sbc/$$(basename $$f .c).o $$f || exit 1; done
	$(CC) $(filter-out -O2 -Wframe-larger-than=%,$(CFLAGS)) $(SAN) -Isrc -isystem $(SBC)/include -o $@ tests/sound.c src/sound.c build/sbc/*.o

# the parts share nothing, so they run at the same time
CHECKS = check-swap check-files check-keys check-link check-mac check-asan check-sim check-sound
check: picoos-mac build/picoos-asan build/sim/picoos-sim build/hidkeys-test build/ytlink-test build/swap-test build/flashfs-test build/sound-test
	@$(MAKE) --no-print-directory -j4 $(CHECKS)
check-swap:
	build/swap-test
check-files:
	build/flashfs-test
check-keys:
	build/hidkeys-test
check-link:
	build/ytlink-test
check-sound:
	python3 tests/sound.py build/sound-test
check-mac:
	python3 tests/check.py ./picoos-mac
check-asan:
	python3 tests/check.py build/picoos-asan
check-sim:
	python3 tests/sim.py build/sim/picoos-sim

# the player: github.com/IFAKA/pico-player
YT ?= $(firstword $(wildcard ../player ../../../../player))
PICO_SDK_PATH ?= $(HOME)/pico-sdk
PICO_TC ?= $(HOME)/toolchains/arm-gnu-14.3/arm-gnu-toolchain-14.3.rel1-darwin-arm64-arm-none-eabi/bin
pico:
	PICO_SDK_PATH=$(PICO_SDK_PATH) PICO_TOOLCHAIN_PATH=$(PICO_TC) PICO_MBEDTLS_PATH=$(PICO_MBEDTLS_PATH) cmake -S $(YT) -B $(YT)/build -G Ninja \
		-DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DOS=$(CURDIR)
	cmake --build $(YT)/build
	PICO_SDK_PATH=$(PICO_SDK_PATH) PICO_TOOLCHAIN_PATH=$(PICO_TC) PICO_MBEDTLS_PATH=$(PICO_MBEDTLS_PATH) cmake -S pico -B build/pico -G Ninja -DNL=$(abspath $(NL)) \
		-DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_FULLY_DISCONNECTED=ON
	PICO_MBEDTLS_PATH=$(PICO_MBEDTLS_PATH) cmake --build build/pico
	python3 pico/report.py build/pico/picoos.elf
	@$(MAKE) --no-print-directory music video

# `music` on the headphones: the player repo's music.c as an app inside picoos, at MUSIC_AT (src/layout.h)
music:
	@mkdir -p build
	rm -f build/music.elf
	if [ -f "$(YT)/music.c" ]; then $(PICO_TC)/arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -O2 -std=gnu11 \
		-ffunction-sections -fdata-sections -w -Isrc -I$(YT) -nostartfiles --specs=nano.specs -T apps/app.ld \
		-Wl,--defsym,SLOT=0x103E0000,--defsym,SLOT_SIZE=0x1F000,--gc-sections -o build/music.elf $(YT)/music.c src/roots.c -lm \
		&& $(PICO_TC)/arm-none-eabi-size build/music.elf; fi

# `yt` as an app inside picoos, in the player's slot (its video.c and decoder). It takes the RAM from VIDEO_RAM on.
VIDEO_RAM ?= 0x2002D800
video:
	@mkdir -p build
	rm -f build/video.elf
	if [ -f "$(YT)/video.c" ]; then $(PICO_TC)/arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -O3 -std=gnu11 \
		-ffunction-sections -fdata-sections -w -DARMV8 -DDISABLE_MULTI -DPICO_BUILD -Isrc -I$(YT) -I$(YT)/dec -nostartfiles --specs=nano.specs \
		-T apps/app.ld -Wl,--defsym,SLOT=0x10310000,--defsym,SLOT_SIZE=0x98000,--defsym,RAM_AT=$(VIDEO_RAM),--gc-sections \
		-o build/video.elf $(YT)/video.c $(YT)/ithread_stub.c $(YT)/dec/*.c src/roots.c -lm \
		&& $(PICO_TC)/arm-none-eabi-size build/video.elf; fi

# the example app: it runs inside picoos (src/core.h). `picoos install` puts it on the board
hello:
	@mkdir -p build
	$(PICO_TC)/arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -Os -std=c11 -Wall -Wextra -Werror -Wframe-larger-than=512 \
		-ffunction-sections -Isrc -nostartfiles --specs=nano.specs -T apps/app.ld -Wl,--gc-sections -o build/hello.elf apps/hello/hello.c
	$(PICO_TC)/arm-none-eabi-size build/hello.elf

# build/update/*.bin: what `update` on the Pico fetches
update-files: browser
	python3 pico/update_files.py build/update build/pico/picoos.elf $(YT)/build/ytplay.elf $(BROWSER)/build/pico/browser.elf

# one file with everything, for people who do not build: build/picoos.uf2
BROWSER ?= $(firstword $(wildcard ../browser ../../../../browser))
# for both, or `update` could get an old browser; the Action has none
browser: pico
	if [ -d "$(BROWSER)" ]; then mkdir -p $(BROWSER)/build && $(MAKE) -C $(BROWSER) pico PICO_TC=$(PICO_TC) OS=$(CURDIR); fi
release: browser
	python3 pico/release.py build/picoos.uf2 build/pico/stage0.uf2 build/pico/picoos.uf2 $(YT)/build/ytplay.uf2 $(BROWSER)/build/pico/browser.uf2

clean:
	rm -rf build picoos-mac

.PHONY: all run check e2e $(CHECKS) clean pico hello music release browser update-files
