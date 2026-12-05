#include "common.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

volatile sig_atomic_t interrupted;

static void on_signal(int signal)
{
    interrupted = signal;
}

int install_signals(void)
{
    struct sigaction action = {.sa_handler = on_signal};
    if (sigemptyset(&action.sa_mask) < 0 ||
        sigaction(SIGINT, &action, NULL) < 0 ||
        sigaction(SIGTERM, &action, NULL) < 0) {
        perror("sigaction");
        return -1;
    }
    return 0;
}

int64_t now_ms(void)
{
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) < 0) {
        perror("clock_gettime");
        abort();
    }
    return (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

int parse_i32(const char *text, int32_t *value)
{
    char *end;
    errno = 0;
    intmax_t number = strtoimax(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE ||
        number < INT32_MIN || number > INT32_MAX) {
        return 0;
    }
    *value = (int32_t)number;
    return 1;
}

void endpoint(char address[ADDRESS_SIZE], const char *directory, uint32_t token)
{
    if (token) {
        snprintf(address, ADDRESS_SIZE, "ipc://%s/node-%" PRIu32, directory, token);
    } else {
        snprintf(address, ADDRESS_SIZE, "ipc://%s/control", directory);
    }
}

void routing_id(unsigned char id[5], uint32_t token)
{
    id[0] = 'n';
    memcpy(id + 1, &token, sizeof token);
}

int zmq_failure(const char *operation)
{
    fprintf(stderr, "%s: %s\n", operation, zmq_strerror(zmq_errno()));
    return -1;
}

void *open_socket(void *context, int type)
{
    void *socket = zmq_socket(context, type);
    if (!socket) {
        zmq_failure("zmq_socket");
        return NULL;
    }

    const int zero = 0, watermark = 2 * MAX_REQUESTS;
    const int64_t maximum = INT64_C(512) * 1024 * 1024;
    if (zmq_setsockopt(socket, ZMQ_LINGER, &zero, sizeof zero) < 0 ||
        zmq_setsockopt(socket, ZMQ_SNDHWM, &watermark, sizeof watermark) < 0 ||
        zmq_setsockopt(socket, ZMQ_RCVHWM, &watermark, sizeof watermark) < 0 ||
        zmq_setsockopt(socket, ZMQ_MAXMSGSIZE, &maximum, sizeof maximum) < 0) {
        zmq_failure("zmq_setsockopt");
        close_socket(socket);
        return NULL;
    }
    return socket;
}

void close_socket(void *socket)
{
    if (socket && zmq_close(socket) < 0) {
        zmq_failure("zmq_close");
    }
}

void close_context(void *context)
{
    if (context) {
        while (zmq_ctx_term(context) < 0) {
            if (zmq_errno() != EINTR) {
                zmq_failure("zmq_ctx_term");
                break;
            }
        }
    }
}

void close_frame(zmq_msg_t *frame)
{
    if (zmq_msg_close(frame) < 0) {
        zmq_failure("zmq_msg_close");
    }
}

int receive_frame(void *socket, zmq_msg_t *frame)
{
    int result;
    do {
        result = zmq_msg_recv(frame, socket, ZMQ_DONTWAIT);
    } while (result < 0 && zmq_errno() == EINTR);
    if (result >= 0) {
        return 1;
    }
    return zmq_errno() == EAGAIN ? 0 : zmq_failure("zmq_msg_recv");
}

int receive_single(void *socket, zmq_msg_t *frame)
{
    int received = receive_frame(socket, frame);
    if (received <= 0 || !zmq_msg_more(frame)) {
        return received;
    }
    do {
        received = receive_frame(socket, frame);
        if (received <= 0) {
            fputs("Incomplete multipart message\n", stderr);
            return -1;
        }
    } while (zmq_msg_more(frame));
    return 0;
}

int send_frame(void *socket, zmq_msg_t *frame)
{
    int result;
    do {
        result = zmq_msg_send(frame, socket, ZMQ_DONTWAIT);
    } while (result < 0 && zmq_errno() == EINTR);
    if (result >= 0) {
        return 1;
    }
    return zmq_errno() == EAGAIN ? 0 : zmq_failure("zmq_msg_send");
}

static int send_bytes(void *socket, const void *bytes, size_t size, int flags)
{
    int result;
    do {
        result = zmq_send(socket, bytes, size, flags | ZMQ_DONTWAIT);
    } while (result < 0 && zmq_errno() == EINTR);
    if (result >= 0) {
        return 1;
    }
    int error = zmq_errno();
    return error == EAGAIN || error == EHOSTUNREACH ? 0 : zmq_failure("zmq_send");
}

int send_message(void *socket, const Message *message)
{
    return send_bytes(socket, message, sizeof *message, 0);
}

int route_message(void *socket, uint32_t token, const Message *message)
{
    unsigned char id[5];
    routing_id(id, token);
    int sent = send_bytes(socket, id, sizeof id, ZMQ_SNDMORE);
    if (sent <= 0) {
        return sent;
    }
    if (send_message(socket, message) != 1) {
        fputs("Incomplete ROUTER message\n", stderr);
        return -1;
    }
    return 1;
}

size_t payload_offset(uint32_t hops)
{
    return sizeof(Message) + (size_t)hops * sizeof(uint32_t);
}

uint32_t route_token(zmq_msg_t *frame, uint32_t position)
{
    uint32_t token;
    const char *bytes = zmq_msg_data(frame);
    memcpy(&token, bytes + payload_offset(position), sizeof token);
    return token;
}
