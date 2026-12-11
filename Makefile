# cnc - one Makefile builds and tests everything
#
#   make            build bin/cnc (the controller) and bin/cncd (the agent)
#   make test       unit tests, end-to-end tests, then confctl's own tests
#   make check      the unit and end-to-end tests with AddressSanitizer and UBSan
#   make install    install to $(PREFIX) (default /usr/local)
#   make clean      remove build output

CC      ?= cc
PREFIX  ?= /usr/local
CFLAGS  ?= -O2 -g
LDFLAGS ?=
# kept apart from CFLAGS so that "make CFLAGS=..." (as make check does) keeps them
CNC_CFLAGS := -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Wshadow -Wno-unused-parameter

BUILD   := build
SRC     := src/util.c src/sha256.c src/model.c src/resolve.c src/journal.c src/snapshot.c src/backup.c src/gz.c src/logparse.c src/logread.c src/logsrc.c src/logwire.c src/logpull.c src/session.c src/mon.c src/http.c src/notify.c src/apply.c src/noise.c src/conn.c src/io.c src/daemon.c \
           src/agents.c src/serve.c src/ctl.c
OBJ     := $(SRC:src/%.c=$(BUILD)/%.o) $(BUILD)/monocypher.o $(BUILD)/tp.o
LIBS    := -lm -pthread -ldl
TESTS   := tests/unit.c

.PHONY: all test unit e2e confctl-test check install clean

all: bin/cnc bin/cncd

$(BUILD)/%.o: src/%.c src/*.h | $(BUILD)
	$(CC) $(CNC_CFLAGS) $(CFLAGS) -c -o $@ $<

$(BUILD):
	mkdir -p $(BUILD)

# vendored, with its own (fewer) warnings
$(BUILD)/monocypher.o: vendor/monocypher/monocypher.c vendor/monocypher/monocypher.h | $(BUILD)
	$(CC) -std=c99 $(CFLAGS) -c -o $@ $<

# libtp: tasks with their own stacks, switched in signal handlers. It is built
# without sanitizers (make check), which do not follow those switches.
$(BUILD)/tp.o: vendor/libtp/tp.c vendor/libtp/tp.h | $(BUILD)
	$(CC) -std=gnu11 -O2 -g -c -o $@ $<

bin/cnc: $(OBJ) $(BUILD)/main.o
	@mkdir -p bin
	$(CC) $(CNC_CFLAGS) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LIBS)

bin/cncd: $(OBJ) $(BUILD)/cncd.o
	@mkdir -p bin
	$(CC) $(CNC_CFLAGS) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LIBS)

$(BUILD)/unit: $(TESTS) $(OBJ) src/*.h
	$(CC) $(CNC_CFLAGS) $(CFLAGS) -Isrc -o $@ $(TESTS) $(OBJ) $(LDFLAGS) $(LIBS)

$(BUILD)/noise_test: tests/noise_test.c tests/noise_vectors.h $(OBJ) src/*.h
	$(CC) $(CNC_CFLAGS) $(CFLAGS) -Isrc -o $@ tests/noise_test.c $(OBJ) $(LDFLAGS) $(LIBS)

test: unit e2e confctl-test

unit: $(BUILD)/unit $(BUILD)/noise_test
	./$(BUILD)/unit
	./$(BUILD)/noise_test

e2e: bin/cnc bin/cncd
	sh tests/e2e.sh ./bin/cnc ./bin/cncd

# confctl is vendored in vendor/confctl (see vendor/confctl/COMMIT) and needs python3
confctl-test:
	cd vendor/confctl && python3 -m unittest discover -s tests -q

# -fno-sanitize-recover: the first sanitizer report fails the run. With
# recovery on, a report only printed and the test went on (and gcc warned about
# the null-argument path that UBSan's recovery leaves behind, apply.c "--%s").
check:
	$(MAKE) clean
	$(MAKE) unit e2e CFLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -Wno-format-truncation" \
	             LDFLAGS="-fsanitize=address,undefined"

install: bin/cnc bin/cncd
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 bin/cnc $(DESTDIR)$(PREFIX)/bin/cnc
	install -m 755 bin/cncd $(DESTDIR)$(PREFIX)/bin/cncd
	install -d $(DESTDIR)$(PREFIX)/lib/cnc
	rm -rf $(DESTDIR)$(PREFIX)/lib/cnc/confctl
	cp -R vendor/confctl $(DESTDIR)$(PREFIX)/lib/cnc/confctl

clean:
	rm -rf $(BUILD) bin
