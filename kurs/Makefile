CC = gcc
CPPFLAGS += -Ivariant23 $(shell pkg-config --cflags libzmq 2>/dev/null)
CFLAGS = -std=gnu11 -Wall -Wextra -Wpedantic -g
LDLIBS = $(shell pkg-config --libs libzmq 2>/dev/null || echo -lzmq)

.PHONY: all clean

all: chat-server chat-client

chat-server: variant23/server.c variant23/wire.c variant23/wire.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(filter %.c,$^) -o $@ $(LDLIBS)

chat-client: variant23/client.c variant23/wire.c variant23/wire.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(filter %.c,$^) -o $@ $(LDLIBS)

clean:
	rm -f chat-server chat-client
