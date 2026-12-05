#ifndef COMMON_H
#define COMMON_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <zmq.h>

enum { MAX_NUMBERS = 100000000, MAX_REQUESTS = 32, ADDRESS_SIZE = 96 };

typedef enum {
    MSG_READY = 1, MSG_INTERVAL, MSG_BEAT, MSG_PING, MSG_PONG,
    MSG_STOP, MSG_EXEC, MSG_RESULT, MSG_FAILED
} MessageKind;

typedef struct {
    uint32_t kind;
    uint32_t hops;
    uint32_t position;
    uint32_t count;
    uint64_t request;
    int64_t value;
} Message;

extern volatile sig_atomic_t interrupted;

int install_signals(void);
int64_t now_ms(void);
int parse_i32(const char *text, int32_t *value);
void endpoint(char address[ADDRESS_SIZE], const char *directory, uint32_t token);
void routing_id(unsigned char id[5], uint32_t token);
void *open_socket(void *context, int type);
void close_socket(void *socket);
void close_context(void *context);
void close_frame(zmq_msg_t *frame);
int receive_frame(void *socket, zmq_msg_t *frame);
int receive_single(void *socket, zmq_msg_t *frame);
int send_frame(void *socket, zmq_msg_t *frame);
int send_message(void *socket, const Message *message);
int route_message(void *socket, uint32_t token, const Message *message);
size_t payload_offset(uint32_t hops);
uint32_t route_token(zmq_msg_t *frame, uint32_t position);
int zmq_failure(const char *operation);

#endif
