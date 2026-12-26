#include "wire.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef enum { CONNECTING, ONLINE, QUITTING, FINISHED, FAILED } State;

typedef struct {
    void *socket;
    State state;
    int64_t deadline;
    int64_t next_ping;
    char line[FRAME_LIMIT + 1];
    size_t used;
    bool discard;
} Client;

static void help(void) {
    puts("/users | /groups | /create GROUP | /join GROUP | /leave GROUP");
    puts("/msg LOGIN TEXT | /say GROUP TEXT | /help | /quit");
}

static bool transmit(Client *client, const char *packet) {
    if (send_frame(client->socket, packet, strlen(packet), 0) < 0) {
        fprintf(stderr, "ERR QUEUE_UNAVAILABLE\n");
        return false;
    }
    return true;
}

static void quit(Client *client) {
    client->state = transmit(client, "QUIT") ? QUITTING : FAILED;
    client->deadline = now_ms() + 2000;
}

static void display(Client *client, Frame *frame) {
    char *fields[5];
    int count = split_fields(frame, fields, 5);
    if (count == 1 && !strcmp(fields[0], "PONG")) {
        if (client->state == ONLINE) {
            client->deadline = now_ms() + LEASE_MS;
        }
    } else if (count == 2 && !strcmp(fields[0], "ERR")) {
        printf("ERR %s\n", fields[1]);
        /* While waiting for QUIT, errors may belong to earlier commands. */
        if (client->state == CONNECTING || !strcmp(fields[1], "LOGIN_REQUIRED")) {
            client->state = FAILED;
        }
    } else if (count == 3 && !strcmp(fields[0], "DM") &&
               valid_name(fields[1]) && valid_text(fields[2])) {
        printf("[DM %s] %s\n", fields[1], fields[2]);
    } else if (count == 4 && !strcmp(fields[0], "GROUP") && valid_name(fields[1]) &&
               valid_name(fields[2]) && valid_text(fields[3])) {
        printf("[#%s %s] %s\n", fields[1], fields[2], fields[3]);
    } else if (count >= 2 && !strcmp(fields[0], "OK")) {
        for (int i = 0; i < count; ++i) {
            printf("%s%s", i ? " " : "", fields[i]);
        }
        putchar('\n');
        if (!strcmp(fields[1], "HELLO") && client->state == CONNECTING) {
            client->state = ONLINE;
            client->deadline = now_ms() + LEASE_MS;
            help();
        } else if (!strcmp(fields[1], "QUIT")) {
            client->state = FINISHED;
        }
    } else {
        fprintf(stderr, "Invalid server reply\n");
        client->state = FAILED;
    }
}

static char *word(char **input) {
    char *start = *input + strspn(*input, " \t\r\v\f");
    char *end = start + strcspn(start, " \t\r\v\f");
    if (*end) {
        *end++ = '\0';
    }
    *input = end + strspn(end, " \t\r\v\f");
    return start;
}

static void command(Client *client, char *line) {
    char *verb = word(&line);
    if (!*verb) {
        return;
    }
    if (!strcmp(verb, "/users") || !strcmp(verb, "/groups") ||
        !strcmp(verb, "/help") || !strcmp(verb, "/quit")) {
        if (*line) {
            fprintf(stderr, "ERR UNEXPECTED_ARGUMENT\n");
        } else if (!strcmp(verb, "/help")) {
            help();
        } else if (!strcmp(verb, "/quit")) {
            quit(client);
        } else {
            transmit(client, !strcmp(verb, "/users") ? "USERS" : "GROUPS");
        }
        return;
    }
    char *name = word(&line);
    if (!valid_name(name)) {
        fprintf(stderr, "ERR BAD_NAME\n");
        return;
    }
    char packet[TEXT_LIMIT + NAME_LIMIT + 16];
    if (!strcmp(verb, "/msg") || !strcmp(verb, "/say")) {
        if (!valid_text(line)) {
            fprintf(stderr, "ERR BAD_MESSAGE\n");
            return;
        }
        const char *type = !strcmp(verb, "/msg") ? "DM" : "SEND";
        snprintf(packet, sizeof(packet), "%s\t%s\t%s", type, name, line);
    } else {
        if (*line) {
            fprintf(stderr, "ERR UNEXPECTED_ARGUMENT\n");
            return;
        }
        const char *type;
        if (!strcmp(verb, "/create")) {
            type = "CREATE";
        } else if (!strcmp(verb, "/join")) {
            type = "JOIN";
        } else if (!strcmp(verb, "/leave")) {
            type = "LEAVE";
        } else {
            fprintf(stderr, "ERR BAD_COMMAND\n");
            return;
        }
        snprintf(packet, sizeof(packet), "%s\t%s", type, name);
    }
    transmit(client, packet);
}

static void finish_line(Client *client) {
    if (!client->discard && client->used) {
        if (client->line[client->used - 1] == '\r') {
            --client->used;
        }
        client->line[client->used] = '\0';
        command(client, client->line);
    }
    client->used = 0;
    client->discard = false;
}

static void read_input(Client *client) {
    char buffer[FRAME_LIMIT];
    ssize_t count = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (count < 0) {
        if (errno != EINTR) {
            perror("stdin");
            client->state = FAILED;
        }
        return;
    }
    if (!count) {
        finish_line(client);
        if (client->state == ONLINE) {
            quit(client);
        }
        return;
    }
    for (ssize_t i = 0; i < count && client->state == ONLINE; ++i) {
        if (buffer[i] == '\n') {
            finish_line(client);
        } else if (!client->discard) {
            if (client->used == FRAME_LIMIT || !buffer[i]) {
                fprintf(stderr, "ERR %s\n", buffer[i] ? "LINE_TOO_LONG" : "BAD_MESSAGE");
                client->discard = true;
            } else {
                client->line[client->used++] = buffer[i];
            }
        }
    }
}

static int run(Client *client, const char *login) {
    char hello[NAME_LIMIT + 8];
    snprintf(hello, sizeof(hello), "HELLO\t%s", login);
    if (!transmit(client, hello)) {
        return 1;
    }
    client->deadline = now_ms() + 4000;
    zmq_pollitem_t items[] = {
        {client->socket, 0, ZMQ_POLLIN, 0},
        {NULL, STDIN_FILENO, ZMQ_POLLIN, 0}
    };
    while (!stopping && client->state != FINISHED && client->state != FAILED) {
        int count = client->state == ONLINE ? 2 : 1;
        if (zmq_poll(items, count, 100) < 0) {
            if (zmq_errno() == EINTR) {
                continue;
            }
            fprintf(stderr, "zmq_poll: %s\n", zmq_strerror(zmq_errno()));
            return 1;
        }
        if (items[0].revents & ZMQ_POLLIN) {
            Frame frame;
            if (receive_frame(client->socket, &frame) < 0 || frame.more) {
                fprintf(stderr, "Invalid server frame\n");
                return 1;
            }
            display(client, &frame);
        }
        if (count == 2 && client->state == ONLINE &&
            (items[1].revents & (ZMQ_POLLIN | ZMQ_POLLERR))) {
            read_input(client);
        }
        int64_t now = now_ms();
        if (client->state == FINISHED || client->state == FAILED) {
            break;
        }
        if (now >= client->deadline) {
            fprintf(stderr, "Server response timed out\n");
            return 1;
        }
        if (client->state == ONLINE && now >= client->next_ping) {
            transmit(client, "PING");
            client->next_ping = now + 1000;
        }
    }
    if (stopping && client->state == ONLINE) {
        transmit(client, "QUIT");
    }
    return client->state == FAILED ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3 || !valid_name(argv[1])) {
        fprintf(stderr, "Usage: chat-client LOGIN [endpoint]\n");
        return 2;
    }
    Transport transport = {0};
    if (open_transport(&transport, ZMQ_DEALER, argc == 3 ? argv[2] : default_endpoint) < 0) {
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    Client client = {.socket = transport.socket, .state = CONNECTING};
    int result = run(&client, argv[1]);
    close_transport(&transport);
    return result;
}
