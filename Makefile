CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -Wall -Wextra -Iinclude -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE
LDFLAGS += -ldl

SRC = $(wildcard src/*.c)
OUT = tinyshell
PREFIX ?= /usr/local

all: $(OUT)

$(OUT): $(SRC) $(wildcard include/*.h)
	$(CC) $(CFLAGS) $(SRC) $(LDFLAGS) -o $(OUT)

examples/plugins/demo.so: examples/plugins/demo.c include/plugin.h
	$(CC) $(CFLAGS) -fPIC -shared $< -o $@

plugins: all examples/plugins/demo.so

run: all
	./$(OUT)

test: all
	./tests/run.sh

install: all
	mkdir -p $(DESTDIR)$(PREFIX)/bin
	cp $(OUT) $(DESTDIR)$(PREFIX)/bin/$(OUT)
	chmod 755 $(DESTDIR)$(PREFIX)/bin/$(OUT)

clean:
	rm -rf $(OUT) $(OUT).dSYM

.PHONY: all plugins run test install clean
