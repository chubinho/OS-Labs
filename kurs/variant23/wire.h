#ifndef CHAT_WIRE_H
#define CHAT_WIRE_H

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <zmq.h>

enum {
    NAME_LIMIT = 24,
    TEXT_LIMIT = 2048,
    FRAME_LIMIT = 4096,
    LEASE_MS = 6000
};

typedef struct {
    void *context;
    void *socket;
} Transport;

typedef struct {
    char data[FRAME_LIMIT + 1];
    size_t size;
    bool more;
} Frame;

extern volatile sig_atomic_t stopping;
extern const char default_endpoint[];

int64_t now_ms(void);
int open_transport(Transport *transport, int type, const char *endpoint);
void close_transport(Transport *transport);
int receive_frame(void *socket, Frame *frame);
int send_frame(void *socket, const void *data, size_t size, int flags);
int split_fields(Frame *frame, char **fields, int capacity);
bool valid_name(const char *name);
bool valid_text(const char *text);

#endif
