#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include "common.h"
#include "console.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

typedef struct Node {
    struct Node *next;
    int32_t id;
    uint32_t token;
    pid_t pid;
    int ready;
    int missed;
    int interval_pending;
    int64_t last_beat;
} Node;

typedef struct {
    uint64_t number;
    Action action;
    int32_t id;
    uint32_t target;
    uint32_t *path;
    uint32_t hops;
    uint32_t count;
    int64_t deadline;
} Pending;

typedef struct {
    Node *node;
    Action action;
    int64_t deadline;
    int timed_out;
} Transition;

typedef struct {
    char directory[sizeof "/tmp/osi-XXXXXX"];
    char *worker;
    void *context;
    void *control;
    void *first_link;
    uint32_t first_token;
    uint32_t next_token;
    uint64_t next_request;
    Node *nodes;
    Pending requests[MAX_REQUESTS];
    size_t pending_numbers;
    int pending_count;
    int64_t interval;
    Transition transition;
    int failed;
} Controller;

static Node *find_node(Controller *controller, int32_t id)
{
    for (Node *node = controller->nodes; node; node = node->next) {
        if (node->id == id) {
            return node;
        }
    }
    return NULL;
}

static Node *by_token(Controller *controller, uint32_t token)
{
    for (Node *node = controller->nodes; node; node = node->next) {
        if (node->token == token) {
            return node;
        }
    }
    return NULL;
}

static int available(const Node *node)
{
    return node && node->ready && node->pid > 0 && !node->missed;
}

static void detach_node(Controller *controller, Node *node)
{
    Node **entry = &controller->nodes;
    while (*entry != node) {
        entry = &(*entry)->next;
    }
    *entry = node->next;
    free(node);
}

static void signal_worker(pid_t pid, int signal)
{
    if (kill(pid, signal) < 0 && errno != ESRCH) {
        fprintf(stderr, "kill PID=%ld: %s\n", (long)pid, strerror(errno));
    }
}

static int wait_worker(Node *node, int flags, int *status)
{
    pid_t result;
    do {
        result = waitpid(node->pid, status, flags);
    } while (result < 0 && errno == EINTR);
    if (result == 0) {
        return 0;
    }
    if (result < 0) {
        int error = errno;
        fprintf(stderr, "waitpid PID=%ld: %s\n", (long)node->pid, strerror(error));
        *status = -1;
        if (error != ECHILD) {
            return 0;
        }
    } else if (WIFEXITED(*status)) {
        fprintf(stderr, "[controller PID=%ld] reaped id=%" PRId32 " PID=%ld exit=%d\n",
                (long)getpid(), node->id, (long)node->pid, WEXITSTATUS(*status));
    } else if (WIFSIGNALED(*status)) {
        fprintf(stderr, "[controller PID=%ld] reaped id=%" PRId32 " PID=%ld signal=%d\n",
                (long)getpid(), node->id, (long)node->pid, WTERMSIG(*status));
    }
    node->pid = 0;
    return 1;
}

static void unlink_node_socket(Controller *controller, uint32_t token)
{
    char address[ADDRESS_SIZE];
    endpoint(address, controller->directory, token);
    if (unlink(address + sizeof "ipc://" - 1) < 0 && errno != ENOENT) {
        perror("unlink worker socket");
    }
}

static void reap_workers(Controller *controller)
{
    for (Node *node = controller->nodes, *next; node; node = next) {
        next = node->next;
        int status;
        if (node->pid <= 0 || !wait_worker(node, WNOHANG, &status)) {
            continue;
        }
        unlink_node_socket(controller, node->token);
        if (controller->first_token == node->token) {
            close_socket(controller->first_link);
            controller->first_link = NULL;
            controller->first_token = 0;
        }

        Transition *change = &controller->transition;
        if (change->node != node) {
            continue;
        }
        if (change->action == CMD_CREATE) {
            puts("Error: Worker did not start");
            detach_node(controller, node);
        } else if (!change->timed_out && status >= 0 && WIFEXITED(status) &&
                   WEXITSTATUS(status) == 0) {
            puts("Ok");
            detach_node(controller, node);
        } else {
            puts("Error: Node is unavailable");
        }
        *change = (Transition){0};
    }
}

static int control_message(Controller *controller, Node *node, Message message)
{
    int sent = route_message(controller->control, node->token, &message);
    if (sent < 0) {
        controller->failed = 1;
    }
    return sent == 1;
}

static void create_node(Controller *controller, int32_t id, int32_t parent)
{
    if (id == -1) {
        puts("Error: Reserved id");
        return;
    }
    if (find_node(controller, id)) {
        puts("Error: Already exists");
        return;
    }
    if (parent != -1) {
        puts("Error: Parent not found");
        return;
    }
    if (controller->next_token == 0) {
        puts("Error: Node identifier space exhausted");
        return;
    }

    Node *node = calloc(1, sizeof *node);
    if (!node) {
        puts("Error: Not enough memory");
        return;
    }
    node->id = id;
    node->token = controller->next_token++;
    char token[16], pid[32];
    snprintf(token, sizeof token, "%" PRIu32, node->token);
    snprintf(pid, sizeof pid, "%ld", (long)getpid());
    char *args[] = {controller->worker, controller->directory, token, pid, NULL};

    int error = posix_spawn(&node->pid, controller->worker, NULL, NULL, args, environ);
    if (error) {
        printf("Error: %s\n", strerror(error));
        free(node);
        return;
    }
    Node **tail = &controller->nodes;
    while (*tail) {
        tail = &(*tail)->next;
    }
    *tail = node;
    controller->transition = (Transition){node, CMD_CREATE, now_ms() + 3000, 0};
}

static void remove_node(Controller *controller, int32_t id)
{
    Node *node = find_node(controller, id);
    if (!node) {
        puts("Error: Not found");
    } else if (!available(node) || !control_message(controller, node, (Message){.kind = MSG_STOP})) {
        puts("Error: Node is unavailable");
    } else {
        controller->transition = (Transition){node, CMD_REMOVE, now_ms() + 1500, 0};
    }
}

static void exec_error(int32_t id, const char *reason)
{
    printf("Error:%" PRId32 ": %s\n", id, reason);
}

static void add_pending(Controller *controller, Pending request)
{
    for (size_t i = 0; i < MAX_REQUESTS; ++i) {
        if (!controller->requests[i].number) {
            controller->requests[i] = request;
            controller->pending_numbers += request.count;
            ++controller->pending_count;
            return;
        }
    }
    abort();
}

static void finish_pending(Controller *controller, Pending *request)
{
    free(request->path);
    controller->pending_numbers -= request->count;
    --controller->pending_count;
    *request = (Pending){0};
}

static int connect_first(Controller *controller, uint32_t first)
{
    if (controller->first_token == first) {
        return 1;
    }
    void *socket = open_socket(controller->context, ZMQ_PUSH);
    if (!socket) {
        return 0;
    }
    char address[ADDRESS_SIZE];
    endpoint(address, controller->directory, first);
    if (zmq_connect(socket, address) < 0) {
        zmq_failure("zmq_connect first worker");
        close_socket(socket);
        return 0;
    }
    close_socket(controller->first_link);
    controller->first_link = socket;
    controller->first_token = first;
    return 1;
}

static void execute(Controller *controller, const Command *command)
{
    int32_t id = command->id;
    if (!command->count) {
        exec_error(id, strcmp(command->error, "Not enough memory") == 0 ?
                       command->error : "Invalid sum arguments");
        return;
    }
    Node *target = find_node(controller, id);
    if (!target) {
        exec_error(id, "Not found");
        return;
    }
    if (!available(target)) {
        exec_error(id, "Node is unavailable");
        return;
    }

    uint32_t hops = 0;
    for (Node *node = controller->nodes; node != target->next; node = node->next) {
        if (available(node)) {
            ++hops;
        }
    }
    if (hops == 0) {
        exec_error(id, "Node is unavailable");
        return;
    }
    uint32_t *path = malloc((size_t)hops * sizeof *path);
    if (!path) {
        exec_error(id, "Not enough memory");
        return;
    }

    uint32_t index = 0;
    for (Node *node = controller->nodes; node != target->next; node = node->next) {
        if (available(node)) {
            path[index++] = node->token;
        }
    }
    Message message = {
        .kind = MSG_EXEC, .hops = hops, .count = command->count,
        .request = controller->next_request++
    };
    const size_t offset = payload_offset(hops);
    const size_t size = (size_t)command->count * sizeof *command->numbers;
    zmq_msg_t frame;
    if (zmq_msg_init_size(&frame, offset + size) < 0) {
        zmq_failure("zmq_msg_init_size");
        exec_error(id, "Not enough memory");
        free(path);
        return;
    }
    char *bytes = zmq_msg_data(&frame);
    memcpy(bytes, &message, sizeof message);
    memcpy(bytes + sizeof message, path, (size_t)hops * sizeof *path);
    memcpy(bytes + offset, command->numbers, size);
    int sent = connect_first(controller, path[0]) ? send_frame(controller->first_link, &frame) : -1;
    close_frame(&frame);
    if (sent != 1) {
        exec_error(id, sent == 0 ? "Queue is busy" : "Cannot forward or queue request");
        free(path);
        return;
    }

    const int64_t transfers = 1 + (int64_t)(size / (32 * 1024 * 1024));
    add_pending(controller, (Pending){
        .number = message.request, .action = CMD_EXEC, .id = id, .target = target->token,
        .path = path, .hops = hops, .count = command->count,
        .deadline = now_ms() + 8000 + 1000 * transfers * hops
    });
}

static void ping(Controller *controller, int32_t id)
{
    Node *node = find_node(controller, id);
    if (!node) {
        puts("Error: Not found");
        return;
    }
    Message message = {.kind = MSG_PING, .request = controller->next_request++};
    if (node->pid <= 0 || !control_message(controller, node, message)) {
        puts("Ok: 0");
        return;
    }
    add_pending(controller, (Pending){
        .number = message.request, .action = CMD_PING, .id = id,
        .target = node->token, .deadline = now_ms() + 750
    });
}

static void send_interval(Controller *controller, Node *node)
{
    node->interval_pending = !control_message(controller, node, (Message){
        .kind = MSG_INTERVAL, .value = controller->interval
    });
}

static void set_heartbit(Controller *controller, int32_t interval)
{
    controller->interval = interval;
    int64_t now = now_ms();
    for (Node *node = controller->nodes; node; node = node->next) {
        node->last_beat = now;
        node->missed = 0;
        if (node->ready && node->pid > 0) {
            send_interval(controller, node);
        }
    }
    puts("Ok");
}

static void accept_reply(Controller *controller, Node *node, const Message *message)
{
    for (size_t i = 0; i < MAX_REQUESTS; ++i) {
        Pending *request = &controller->requests[i];
        if (!request->number || message->request != request->number) {
            continue;
        }
        if (request->action == CMD_PING && message->kind == MSG_PONG &&
            node->token == request->target) {
            puts("Ok: 1");
        } else if (request->action == CMD_EXEC && message->kind == MSG_RESULT &&
                   node->token == request->target) {
            printf("Ok:%" PRId32 ": %" PRId64 "\n", request->id, message->value);
        } else if (request->action == CMD_EXEC && message->kind == MSG_FAILED) {
            uint32_t hop = 0;
            while (hop < request->hops && request->path[hop] != node->token) {
                ++hop;
            }
            if (hop == request->hops) {
                return;
            }
            exec_error(request->id, "Cannot forward or queue request");
        } else {
            return;
        }
        finish_pending(controller, request);
        return;
    }
}

static void handle_reply(Controller *controller, uint32_t token, const Message *message)
{
    Node *node = by_token(controller, token);
    if (!node || node->pid <= 0) {
        return;
    }
    Transition *change = &controller->transition;
    if (message->kind == MSG_READY && change->node == node &&
        change->action == CMD_CREATE && !change->timed_out) {
        node->ready = 1;
        node->last_beat = now_ms();
        *change = (Transition){0};
        if (controller->interval) {
            send_interval(controller, node);
        }
        printf("Ok: %ld\n", (long)node->pid);
    } else if (message->kind == MSG_BEAT && node->ready) {
        node->last_beat = now_ms();
        node->missed = 0;
    } else {
        accept_reply(controller, node, message);
    }
}

static int receive_reply(Controller *controller)
{
    zmq_msg_t frame;
    if (zmq_msg_init(&frame) < 0) {
        return zmq_failure("zmq_msg_init");
    }
    int result = receive_frame(controller->control, &frame);
    if (result == 1 && zmq_msg_more(&frame)) {
        uint32_t token = 0;
        const unsigned char *id = zmq_msg_data(&frame);
        if (zmq_msg_size(&frame) == 5 && id[0] == 'n') {
            memcpy(&token, id + 1, sizeof token);
        }
        int received = receive_single(controller->control, &frame);
        if (received == 1 && token && zmq_msg_size(&frame) == sizeof(Message)) {
            Message message;
            memcpy(&message, zmq_msg_data(&frame), sizeof message);
            handle_reply(controller, token, &message);
        } else if (received < 0) {
            result = -1;
        }
    }
    close_frame(&frame);
    return result;
}

static void update_timers(Controller *controller)
{
    int64_t now = now_ms();
    Transition *change = &controller->transition;
    if (change->node && !change->timed_out && now >= change->deadline) {
        change->timed_out = 1;
        signal_worker(change->node->pid, SIGKILL);
    }
    if (controller->interval) {
        for (Node *node = controller->nodes; node; node = node->next) {
            if (node->interval_pending && node->pid > 0) {
                send_interval(controller, node);
            }
            if (node->ready && !node->missed && node != change->node &&
                now - node->last_beat >= controller->interval * 4) {
                node->missed = 1;
                printf("Heartbit: node %" PRId32 " is unavailable now\n", node->id);
            }
        }
    }

    for (size_t i = 0; i < MAX_REQUESTS; ++i) {
        Pending *request = &controller->requests[i];
        if (!request->number) {
            continue;
        }
        Node *target = by_token(controller, request->target);
        int valid = target && target->pid > 0 && now < request->deadline;
        for (uint32_t j = 0; valid && j < request->hops; ++j) {
            valid = available(by_token(controller, request->path[j]));
        }
        if (!valid) {
            if (request->action == CMD_PING) {
                puts("Ok: 0");
            } else {
                exec_error(request->id, "Node is unavailable");
            }
            finish_pending(controller, request);
        }
    }
}

static int can_dispatch(const Controller *controller, const Command *command)
{
    if (command->action == CMD_REMOVE) {
        return controller->pending_numbers == 0;
    }
    if (command->action == CMD_EXEC || command->action == CMD_PING) {
        return controller->pending_count < MAX_REQUESTS &&
               controller->pending_numbers + command->count <= MAX_NUMBERS;
    }
    return 1;
}

static void dispatch(Controller *controller, const Command *command)
{
    switch (command->action) {
        case CMD_CREATE: create_node(controller, command->id, command->parameter); break;
        case CMD_REMOVE: remove_node(controller, command->id); break;
        case CMD_EXEC: execute(controller, command); break;
        case CMD_PING: ping(controller, command->id); break;
        case CMD_HEARTBIT: set_heartbit(controller, command->parameter); break;
        case CMD_ERROR: printf("Error: %s\n", command->error); break;
        default: break;
    }
}

static int run(Controller *controller)
{
    Console console = {0};
    if (start_console(&console) < 0) {
        return -1;
    }
    Command command = {0};
    int ended = 0;
    while (!interrupted && !controller->failed &&
           (!ended || controller->transition.node || controller->pending_count)) {
        zmq_pollitem_t item = {controller->control, 0, ZMQ_POLLIN, 0};
        long delay = controller->interval > 0 && controller->interval < 10 ?
                     (long)controller->interval : 10;
        if (zmq_poll(&item, 1, delay) < 0 && zmq_errno() != EINTR) {
            controller->failed = 1;
            zmq_failure("zmq_poll");
            break;
        }
        if (item.revents & ZMQ_POLLIN) {
            for (int i = 0, received = 1; i < 128 && received == 1; ++i) {
                received = receive_reply(controller);
                if (received < 0) {
                    controller->failed = 1;
                }
            }
        }

        reap_workers(controller);
        update_timers(controller);
        if (controller->transition.node || ended) {
            continue;
        }
        if (command.action == CMD_NONE) {
            take_command(&console, &command);
        }
        if (command.action != CMD_NONE && can_dispatch(controller, &command)) {
            ended = command.action == CMD_EXIT;
            if (!ended) {
                dispatch(controller, &command);
            }
            free(command.numbers);
            command = (Command){0};
        }
    }
    free(command.numbers);
    stop_console(&console);
    return controller->failed ? -1 : 0;
}

static void finish_workers(Controller *controller)
{
    for (Node *node = controller->nodes; node; node = node->next) {
        if (node->pid > 0 && (controller->failed ||
            !control_message(controller, node, (Message){.kind = MSG_STOP}))) {
            signal_worker(node->pid, SIGTERM);
        }
    }

    int64_t deadline = now_ms() + 500;
    int running = 1;
    while (running && now_ms() < deadline) {
        running = 0;
        for (Node *node = controller->nodes; node; node = node->next) {
            int status;
            if (node->pid > 0 && !wait_worker(node, WNOHANG, &status)) {
                running = 1;
            }
        }
        if (running) {
            struct timespec delay = {.tv_nsec = 10000000};
            if (nanosleep(&delay, NULL) < 0 && errno != EINTR) {
                perror("nanosleep");
                break;
            }
        }
    }
    while (controller->nodes) {
        Node *node = controller->nodes;
        if (node->pid > 0) {
            int status;
            signal_worker(node->pid, SIGKILL);
            wait_worker(node, 0, &status);
        }
        unlink_node_socket(controller, node->token);
        controller->nodes = node->next;
        free(node);
    }
}

static char *worker_program(const char *controller)
{
    const char *slash = strrchr(controller, '/');
    if (!slash) {
        return strdup("./build/worker");
    }
    size_t directory = (size_t)(slash - controller) + 1;
    char *worker = malloc(directory + sizeof "worker");
    if (worker) {
        memcpy(worker, controller, directory);
        memcpy(worker + directory, "worker", sizeof "worker");
    }
    return worker;
}

int main(int argc, char **argv)
{
    if (argc != 1) {
        fprintf(stderr, "Usage: %s\n", argv[0]);
        return 1;
    }
    if (install_signals() < 0) {
        return 1;
    }
    if (setvbuf(stdout, NULL, _IOLBF, 0) != 0) {
        fputs("Cannot set stdout buffering\n", stderr);
        return 1;
    }

    Controller controller = {.directory = "/tmp/osi-XXXXXX", .next_token = 1, .next_request = 1};
    if (!mkdtemp(controller.directory)) {
        perror("mkdtemp");
        return 1;
    }
    char address[ADDRESS_SIZE];
    endpoint(address, controller.directory, 0);
    controller.worker = worker_program(argv[0]);
    controller.context = zmq_ctx_new();
    if (controller.context) {
        controller.control = open_socket(controller.context, ZMQ_ROUTER);
    }

    int result = -1;
    const int mandatory = 1;
    if (!controller.worker) {
        perror("worker path");
    } else if (!controller.context) {
        zmq_failure("zmq_ctx_new");
    } else if (controller.control) {
        if (zmq_setsockopt(controller.control, ZMQ_ROUTER_MANDATORY, &mandatory, sizeof mandatory) < 0) {
            zmq_failure("zmq_setsockopt ZMQ_ROUTER_MANDATORY");
        } else if (zmq_bind(controller.control, address) < 0) {
            zmq_failure("zmq_bind control");
        } else {
            fprintf(stderr, "[controller PID=%ld] IPC=%s\n", (long)getpid(), controller.directory);
            result = run(&controller);
        }
    }

    finish_workers(&controller);
    for (size_t i = 0; i < MAX_REQUESTS; ++i) {
        free(controller.requests[i].path);
    }
    close_socket(controller.first_link);
    close_socket(controller.control);
    close_context(controller.context);
    free(controller.worker);
    if (unlink(address + sizeof "ipc://" - 1) < 0 && errno != ENOENT) {
        perror("unlink controller socket");
    }
    if (rmdir(controller.directory) < 0) {
        perror("rmdir IPC");
        result = -1;
    }
    return interrupted ? 128 + interrupted : result < 0;
}
