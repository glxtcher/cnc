# cnc - one Makefile builds and tests everything
#
#   make            build bin/cnc
#   make test       unit tests, then end-to-end tests
#   make check      make test with AddressSanitizer and UndefinedBehaviorSanitizer
#   make install    install to $(PREFIX) (default /usr/local)
#   make clean      remove build output

CC      ?= cc
PREFIX  ?= /usr/local
CFLAGS  ?= -O2 -g
LDFLAGS ?=
# kept apart from CFLAGS so that "make CFLAGS=..." (as make check does) keeps them
CNC_CFLAGS := -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Wshadow -Wno-unused-parameter

BUILD   := build
SRC     := src/util.c src/sha256.c src/model.c src/resolve.c src/journal.c
OBJ     := $(SRC:src/%.c=$(BUILD)/%.o)
TESTS   := tests/unit.c

.PHONY: all test unit e2e check install clean

all: bin/cnc

$(BUILD)/%.o: src/%.c src/*.h | $(BUILD)
	$(CC) $(CNC_CFLAGS) $(CFLAGS) -c -o $@ $<

$(BUILD):
	mkdir -p $(BUILD)

bin/cnc: $(OBJ) $(BUILD)/main.o
	@mkdir -p bin
	$(CC) $(CNC_CFLAGS) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(BUILD)/unit: $(TESTS) $(OBJ) src/*.h
	$(CC) $(CNC_CFLAGS) $(CFLAGS) -Isrc -o $@ $(TESTS) $(OBJ) $(LDFLAGS)

test: unit e2e

unit: $(BUILD)/unit
	./$(BUILD)/unit

e2e: bin/cnc
	sh tests/e2e.sh ./bin/cnc

check:
	$(MAKE) clean
	$(MAKE) test CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wno-format-truncation" \
	             LDFLAGS="-fsanitize=address,undefined"

install: bin/cnc
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 bin/cnc $(DESTDIR)$(PREFIX)/bin/cnc

clean:
	rm -rf $(BUILD) bin
