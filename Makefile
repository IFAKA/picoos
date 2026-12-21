CC ?= cc
CFLAGS = -std=c11 -Wall -Wextra -Werror -Wframe-larger-than=1024 -O2
SAN = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all
SRC = src/main.c src/shell.c src/edit.c src/fs.c src/term.c src/plat_posix.c
HDR = src/os.h src/plat.h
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

check: picoos build/picoos-asan
	python3 tests/check.py ./picoos build/picoos-asan

clean:
	rm -rf build picoos

.PHONY: all run check clean
