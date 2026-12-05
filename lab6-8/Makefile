CC = cc
CPPFLAGS = -D_POSIX_C_SOURCE=200809L
CFLAGS = -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror
ZMQ_CFLAGS = $(shell pkg-config --cflags libzmq)
ZMQ_LIBS = $(shell pkg-config --libs libzmq)

.PHONY: all clean
all: build/controller build/worker

build:
	mkdir -p build

build/controller: src/controller.c src/console.c src/common.c src/console.h src/common.h | build
	$(CC) $(CPPFLAGS) $(ZMQ_CFLAGS) $(CFLAGS) $(LDFLAGS) -pthread src/controller.c src/console.c src/common.c $(ZMQ_LIBS) -o $@

build/worker: src/worker.c src/common.c src/common.h | build
	$(CC) $(CPPFLAGS) $(ZMQ_CFLAGS) $(CFLAGS) $(LDFLAGS) -pthread src/worker.c src/common.c $(ZMQ_LIBS) -o $@

clean:
	rm -rf build
