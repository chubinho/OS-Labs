#include "wire.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

volatile sig_atomic_t stopping = 0;
const char default_endpoint[] = "tcp://127.0.0.1:5555";

static void stop(int signal_number) {
    (void)signal_number;
    stopping = 1;
}

int64_t now_ms(void) {
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0) {
        perror("clock_gettime");
        stopping = 1;
        return 0;
    }
    return (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

void close_transport(Transport *transport) {
    if (transport->socket) {
        zmq_close(transport->socket);
        transport->socket = NULL;
    }
    if (transport->context) {
        while (zmq_ctx_term(transport->context) < 0 && zmq_errno() == EINTR) {}
        transport->context = NULL;
    }
}

int open_transport(Transport *transport, int type, const char *endpoint) {
    const int linger = 0, limit = 128, mandatory = 1;
    const int64_t max_size = FRAME_LIMIT;
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    transport->context = zmq_ctx_new();
    if (!transport->context) {
        goto fail;
    }
    void *socket = zmq_socket(transport->context, type);
    transport->socket = socket;
    if (!socket ||
        zmq_setsockopt(socket, ZMQ_LINGER, &linger, sizeof(linger)) < 0 ||
        zmq_setsockopt(socket, ZMQ_SNDHWM, &limit, sizeof(limit)) < 0 ||
        zmq_setsockopt(socket, ZMQ_RCVHWM, &limit, sizeof(limit)) < 0 ||
        zmq_setsockopt(socket, ZMQ_MAXMSGSIZE, &max_size, sizeof(max_size)) < 0) {
        goto fail;
    }
    if (type == ZMQ_ROUTER) {
        if (zmq_setsockopt(socket, ZMQ_ROUTER_MANDATORY, &mandatory, sizeof(mandatory)) < 0 ||
            zmq_bind(socket, endpoint) < 0) {
            goto fail;
        }
    } else if (zmq_connect(socket, endpoint) < 0) {
        goto fail;
    }
    return 0;

fail:
    fprintf(stderr, "ZeroMQ: %s\n", zmq_strerror(zmq_errno()));
    close_transport(transport);
    return -1;
}

int receive_frame(void *socket, Frame *frame) {
    int length;
    do {
        length = zmq_recv(socket, frame->data, FRAME_LIMIT, 0);
    } while (length < 0 && zmq_errno() == EINTR);
    if (length < 0 || length > FRAME_LIMIT) {
        return -1;
    }
    int more = 0;
    size_t size = sizeof(more);
    if (zmq_getsockopt(socket, ZMQ_RCVMORE, &more, &size) < 0) {
        return -1;
    }
    frame->more = more != 0;
    frame->size = (size_t)length;
    frame->data[length] = '\0';
    return 0;
}

int send_frame(void *socket, const void *data, size_t size, int flags) {
    int result;
    do {
        result = zmq_send(socket, data, size, flags | ZMQ_DONTWAIT);
    } while (result < 0 && zmq_errno() == EINTR);
    return result;
}

int split_fields(Frame *frame, char **fields, int capacity) {
    if (capacity < 1 || memchr(frame->data, '\0', frame->size)) {
        return 0;
    }
    int count = 1;
    fields[0] = frame->data;
    for (size_t i = 0; i < frame->size; ++i) {
        if (frame->data[i] == '\t') {
            if (count == capacity) {
                return 0;
            }
            frame->data[i] = '\0';
            fields[count++] = frame->data + i + 1;
        }
    }
    return count;
}

bool valid_name(const char *name) {
    const char alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    size_t length = strlen(name);
    return length > 0 && length <= NAME_LIMIT && strspn(name, alphabet) == length;
}

bool valid_text(const char *text) {
    size_t size = strlen(text);
    if (size == 0 || size > TEXT_LIMIT || strspn(text, " ") == size) {
        return false;
    }
    const unsigned char *bytes = (const unsigned char *)text;
    for (size_t i = 0; i < size;) {
        unsigned code = bytes[i++];
        unsigned tail = 0;
        if (code >= 0xc2 && code <= 0xdf) {
            code &= 0x1f;
            tail = 1;
        } else if (code >= 0xe0 && code <= 0xef) {
            code &= 0x0f;
            tail = 2;
        } else if (code >= 0xf0 && code <= 0xf4) {
            code &= 7;
            tail = 3;
        } else if (code >= 0x80) {
            return false;
        }
        if (i + tail > size) {
            return false;
        }
        for (unsigned j = 0; j < tail; ++j) {
            unsigned next = bytes[i++];
            if ((next & 0xc0) != 0x80) {
                return false;
            }
            code = (code << 6) | (next & 0x3f);
        }
        if ((tail == 2 && code < 0x800) || (tail == 3 && code < 0x10000) ||
            code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff) ||
            code < 0x20 || (code >= 0x7f && code <= 0x9f)) {
            return false;
        }
    }
    return true;
}
