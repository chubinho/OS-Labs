#if defined(__linux__)
#define _GNU_SOURCE
#elif defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include "common.h"

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

typedef struct {
    Message message;
    zmq_msg_t *frame;
} Job;

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t available;
    pthread_t thread;
    Job jobs[MAX_REQUESTS];
    Message results[MAX_REQUESTS];
    size_t read_job;
    size_t queued;
    size_t read_result;
    size_t completed;
    size_t outstanding;
    uint32_t token;
    atomic_int stop;
} Calculator;

typedef struct Link {
    struct Link *next;
    void *socket;
    uint32_t token;
    int64_t last_used;
} Link;

typedef struct {
    const char *directory;
    uint32_t token;
    pid_t parent;
    void *context;
    void *control;
    void *incoming;
    Link *links;
    int64_t interval;
    int64_t next_beat;
} Worker;

static void trace_thread(uint32_t token, const char *role)
{
    uint64_t tid = 0;
#if defined(__APPLE__)
    int error = pthread_threadid_np(NULL, &tid);
    if (error) {
        fprintf(stderr, "pthread_threadid_np: %s\n", strerror(error));
    }
#elif defined(__linux__)
    long result = syscall(SYS_gettid);
    if (result < 0) {
        perror("gettid");
    } else {
        tid = (uint64_t)result;
    }
#endif
    fprintf(stderr, "[worker PID=%ld TID=%" PRIu64 "] token=%" PRIu32 " %s\n",
            (long)getpid(), tid, token, role);
}

static void destroy_frame(zmq_msg_t *frame)
{
    close_frame(frame);
    free(frame);
}

static void *calculate(void *argument)
{
    Calculator *calculator = argument;
    trace_thread(calculator->token, "calculator");

    for (;;) {
        pthread_mutex_lock(&calculator->mutex);
        while (!calculator->queued && !atomic_load(&calculator->stop)) {
            pthread_cond_wait(&calculator->available, &calculator->mutex);
        }
        if (atomic_load(&calculator->stop)) {
            pthread_mutex_unlock(&calculator->mutex);
            return NULL;
        }
        Job job = calculator->jobs[calculator->read_job];
        calculator->read_job = (calculator->read_job + 1) % MAX_REQUESTS;
        --calculator->queued;
        pthread_mutex_unlock(&calculator->mutex);

        const char *bytes = zmq_msg_data(job.frame);
        const char *operand = bytes + payload_offset(job.message.hops);
        int64_t sum = 0;
        for (uint32_t i = 0; i < job.message.count; ++i) {
            if (i % 4096 == 0 && atomic_load(&calculator->stop)) {
                break;
            }
            int32_t number;
            memcpy(&number, operand, sizeof number);
            operand += sizeof number;
            sum += number;
        }
        destroy_frame(job.frame);

        pthread_mutex_lock(&calculator->mutex);
        size_t tail = (calculator->read_result + calculator->completed) % MAX_REQUESTS;
        calculator->results[tail] = (Message){
            .kind = MSG_RESULT, .request = job.message.request, .value = sum
        };
        ++calculator->completed;
        pthread_mutex_unlock(&calculator->mutex);
    }
}

static int start_calculator(Calculator *calculator, uint32_t token)
{
    calculator->token = token;
    atomic_init(&calculator->stop, 0);
    int error = pthread_mutex_init(&calculator->mutex, NULL);
    if (error == 0) {
        error = pthread_cond_init(&calculator->available, NULL);
        if (error == 0) {
            error = pthread_create(&calculator->thread, NULL, calculate, calculator);
            if (error == 0) {
                return 0;
            }
            pthread_cond_destroy(&calculator->available);
        }
        pthread_mutex_destroy(&calculator->mutex);
    }
    fprintf(stderr, "start calculator: %s\n", strerror(error));
    return -1;
}

static void stop_calculator(Calculator *calculator)
{
    pthread_mutex_lock(&calculator->mutex);
    atomic_store(&calculator->stop, 1);
    pthread_cond_signal(&calculator->available);
    pthread_mutex_unlock(&calculator->mutex);
    int error = pthread_join(calculator->thread, NULL);
    if (error) {
        fprintf(stderr, "pthread_join calculator: %s\n", strerror(error));
    }

    for (size_t i = 0; i < calculator->queued; ++i) {
        size_t slot = (calculator->read_job + i) % MAX_REQUESTS;
        destroy_frame(calculator->jobs[slot].frame);
    }
    pthread_cond_destroy(&calculator->available);
    pthread_mutex_destroy(&calculator->mutex);
}

static int submit_job(Calculator *calculator, Job job)
{
    pthread_mutex_lock(&calculator->mutex);
    int accepted = calculator->outstanding < MAX_REQUESTS;
    if (accepted) {
        size_t tail = (calculator->read_job + calculator->queued) % MAX_REQUESTS;
        calculator->jobs[tail] = job;
        ++calculator->queued;
        ++calculator->outstanding;
        pthread_cond_signal(&calculator->available);
    }
    pthread_mutex_unlock(&calculator->mutex);
    return accepted;
}

static int send_results(Calculator *calculator, void *control)
{
    int result = 0;
    pthread_mutex_lock(&calculator->mutex);
    while (calculator->completed) {
        result = send_message(control, &calculator->results[calculator->read_result]);
        if (result <= 0) {
            break;
        }
        calculator->read_result = (calculator->read_result + 1) % MAX_REQUESTS;
        --calculator->completed;
        --calculator->outstanding;
    }
    pthread_mutex_unlock(&calculator->mutex);
    return result < 0 ? -1 : 0;
}

static int handle_control(Worker *worker)
{
    zmq_msg_t frame;
    if (zmq_msg_init(&frame) < 0) {
        return zmq_failure("zmq_msg_init");
    }
    int result = receive_single(worker->control, &frame);
    Message message = {0};
    if (result == 1 && zmq_msg_size(&frame) == sizeof message) {
        memcpy(&message, zmq_msg_data(&frame), sizeof message);
    }
    close_frame(&frame);
    if (result < 0) {
        return -1;
    }

    switch (message.kind) {
        case MSG_INTERVAL:
            if (message.value > 0 && message.value <= INT32_MAX) {
                worker->interval = message.value;
                worker->next_beat = now_ms();
            }
            break;
        case MSG_PING:
            message.kind = MSG_PONG;
            if (send_message(worker->control, &message) < 0) {
                return -1;
            }
            break;
        case MSG_STOP: return 0;
    }
    return 1;
}

static Link *link_to(Worker *worker, uint32_t token)
{
    for (Link *link = worker->links; link; link = link->next) {
        if (link->token == token) {
            return link;
        }
    }

    Link *link = malloc(sizeof *link);
    if (!link) {
        return NULL;
    }
    void *socket = open_socket(worker->context, ZMQ_PUSH);
    if (!socket) {
        free(link);
        return NULL;
    }
    char address[ADDRESS_SIZE];
    endpoint(address, worker->directory, token);
    if (zmq_connect(socket, address) < 0) {
        zmq_failure("zmq_connect next worker");
        close_socket(socket);
        free(link);
        return NULL;
    }
    *link = (Link){.next = worker->links, .socket = socket, .token = token};
    worker->links = link;
    return link;
}

static void prune_links(Worker *worker, int64_t oldest)
{
    Link **entry = &worker->links;
    while (*entry) {
        Link *link = *entry;
        if (link->last_used <= oldest) {
            *entry = link->next;
            close_socket(link->socket);
            free(link);
        } else {
            entry = &link->next;
        }
    }
}

static int valid_request(zmq_msg_t *frame, const Message *message, uint32_t token)
{
    size_t size = zmq_msg_size(frame);
    return message->kind == MSG_EXEC && message->count > 0 && message->count <= MAX_NUMBERS &&
           message->hops <= (size - sizeof *message) / sizeof(uint32_t) &&
           message->position < message->hops &&
           size == payload_offset(message->hops) + (size_t)message->count * sizeof(int32_t) &&
           route_token(frame, message->position) == token;
}

static int handle_request(Worker *worker, Calculator *calculator)
{
    zmq_msg_t *frame = malloc(sizeof *frame);
    if (!frame) {
        perror("allocate frame");
        return -1;
    }
    if (zmq_msg_init(frame) < 0) {
        free(frame);
        return zmq_failure("zmq_msg_init");
    }
    int received = receive_single(worker->incoming, frame);
    Message message;
    if (received <= 0 || zmq_msg_size(frame) < sizeof message) {
        destroy_frame(frame);
        return received;
    }
    memcpy(&message, zmq_msg_data(frame), sizeof message);
    if (!valid_request(frame, &message, worker->token)) {
        destroy_frame(frame);
        return 0;
    }

    if (message.position + 1 == message.hops) {
        if (submit_job(calculator, (Job){.message = message, .frame = frame})) {
            return 0;
        }
    } else {
        ++message.position;
        Link *link = link_to(worker, route_token(frame, message.position));
        if (link) {
            link->last_used = now_ms();
            memcpy(zmq_msg_data(frame), &message, sizeof message);
            if (send_frame(link->socket, frame) == 1) {
                destroy_frame(frame);
                return 0;
            }
        }
    }

    destroy_frame(frame);
    Message failed = {.kind = MSG_FAILED, .request = message.request};
    return send_message(worker->control, &failed) < 0 ? -1 : 0;
}

static int run(Worker *worker, Calculator *calculator)
{
    trace_thread(worker->token, "reactor");
    const Message ready = {.kind = MSG_READY};
    if (send_message(worker->control, &ready) != 1) {
        fputs("Cannot enqueue ready message\n", stderr);
        return -1;
    }

    int64_t prune_at = now_ms() + 10000;
    while (!interrupted && getppid() == worker->parent) {
        zmq_pollitem_t items[] = {
            {worker->control, 0, ZMQ_POLLIN, 0},
            {worker->incoming, 0, ZMQ_POLLIN, 0}
        };
        long wait = 10;
        if (worker->interval) {
            int64_t delay = worker->next_beat - now_ms();
            if (delay < wait) {
                wait = delay > 0 ? (long)delay : 0;
            }
        }
        if (zmq_poll(items, 2, wait) < 0 && zmq_errno() != EINTR) {
            return zmq_failure("zmq_poll");
        }
        if (items[0].revents & ZMQ_POLLIN) {
            int keep_running = handle_control(worker);
            if (keep_running <= 0) {
                return keep_running;
            }
        }
        if ((items[1].revents & ZMQ_POLLIN) && handle_request(worker, calculator) < 0) {
            return -1;
        }

        int64_t now = now_ms();
        if (worker->interval && now >= worker->next_beat) {
            const Message beat = {.kind = MSG_BEAT};
            if (send_message(worker->control, &beat) < 0) {
                return -1;
            }
            worker->next_beat = now + worker->interval;
        }
        if (send_results(calculator, worker->control) < 0) {
            return -1;
        }
        if (now >= prune_at) {
            prune_links(worker, now - 60000);
            prune_at = now + 10000;
        }
    }
    return 0;
}

static int connect_worker(Worker *worker)
{
    worker->context = zmq_ctx_new();
    if (!worker->context) {
        return zmq_failure("zmq_ctx_new");
    }
    worker->incoming = open_socket(worker->context, ZMQ_PULL);
    worker->control = open_socket(worker->context, ZMQ_DEALER);
    if (!worker->incoming || !worker->control) {
        return -1;
    }
    char address[ADDRESS_SIZE];
    endpoint(address, worker->directory, worker->token);
    if (zmq_bind(worker->incoming, address) < 0) {
        return zmq_failure("zmq_bind worker");
    }
    unsigned char id[5];
    routing_id(id, worker->token);
    if (zmq_setsockopt(worker->control, ZMQ_ROUTING_ID, id, sizeof id) < 0) {
        return zmq_failure("zmq_setsockopt ZMQ_ROUTING_ID");
    }
    endpoint(address, worker->directory, 0);
    if (zmq_connect(worker->control, address) < 0) {
        return zmq_failure("zmq_connect control");
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fputs("worker is started by controller\n", stderr);
        return 1;
    }
    char *end;
    errno = 0;
    uintmax_t token = strtoumax(argv[2], &end, 10);
    int32_t parent;
    if (argv[2][0] < '0' || argv[2][0] > '9' || *end != '\0' ||
        errno == ERANGE || token == 0 ||
        token > UINT32_MAX || !parse_i32(argv[3], &parent) || parent <= 0 ||
        strlen(argv[1]) >= ADDRESS_SIZE - sizeof "ipc:///node-4294967295") {
        fputs("Invalid worker arguments\n", stderr);
        return 1;
    }
    if (install_signals() < 0) {
        return 1;
    }

    Worker worker = {.directory = argv[1], .token = (uint32_t)token, .parent = (pid_t)parent};
    Calculator calculator = {0};
    int result = connect_worker(&worker);
    if (result == 0) {
        result = start_calculator(&calculator, worker.token);
        if (result == 0) {
            result = run(&worker, &calculator);
            stop_calculator(&calculator);
        }
    }

    prune_links(&worker, INT64_MAX);
    close_socket(worker.incoming);
    close_socket(worker.control);
    close_context(worker.context);
    return interrupted ? 128 + interrupted : result < 0;
}
