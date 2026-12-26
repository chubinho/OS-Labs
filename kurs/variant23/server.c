#include "wire.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_USERS = 64, MAX_GROUPS = 64 };

typedef struct {
    unsigned char id[255];
    size_t size;
} Route;

typedef struct {
    char login[NAME_LIMIT + 1];
    Route route;
    int64_t last_seen;
} Session;

typedef struct {
    char name[NAME_LIMIT + 1];
    uint64_t members;
} Group;

static Session users[MAX_USERS];
static Group groups[MAX_GROUPS];
static void *router;

static bool send_to(const Route *route, const char *body) {
    if (send_frame(router, route->id, route->size, ZMQ_SNDMORE) < 0) {
        return false;
    }
    if (send_frame(router, body, strlen(body), 0) < 0) {
        fprintf(stderr, "ROUTER: %s\n", zmq_strerror(zmq_errno()));
        stopping = 1;
        return false;
    }
    return true;
}

static void error(const Route *route, const char *code) {
    char reply[64];
    snprintf(reply, sizeof(reply), "ERR\t%s", code);
    send_to(route, reply);
}

static int find_session(const Route *route) {
    for (int i = 0; i < MAX_USERS; ++i) {
        const Route *peer = &users[i].route;
        if (users[i].login[0] && peer->size == route->size &&
            memcmp(peer->id, route->id, peer->size) == 0) {
            return i;
        }
    }
    return -1;
}

static int find_user(const char *login) {
    for (int i = 0; i < MAX_USERS; ++i) {
        if (strcmp(users[i].login, login) == 0) {
            return i;
        }
    }
    return -1;
}

static int find_group(const char *name) {
    for (int i = 0; i < MAX_GROUPS; ++i) {
        if (strcmp(groups[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static void leave(Group *group, int user) {
    group->members &= ~(UINT64_C(1) << user);
    if (!group->members) {
        group->name[0] = '\0';
    }
}

static void drop(int user) {
    for (int i = 0; i < MAX_GROUPS; ++i) {
        leave(&groups[i], user);
    }
    users[user] = (Session){0};
}

static void expire(void) {
    int64_t now = now_ms();
    for (int i = 0; i < MAX_USERS; ++i) {
        if (users[i].login[0] && now - users[i].last_seen >= LEASE_MS) {
            drop(i);
        }
    }
}

static void hello(const Route *route, int user, const char *name) {
    if (!name || !valid_name(name)) {
        error(route, "BAD_NAME");
    } else if (user >= 0) {
        error(route, "ALREADY_ONLINE");
    } else if (find_user(name) >= 0) {
        error(route, "NAME_IN_USE");
    } else {
        int slot = find_user("");
        if (slot < 0) {
            error(route, "USER_LIMIT");
        } else if (send_to(route, "OK\tHELLO")) {
            users[slot].route = *route;
            users[slot].last_seen = now_ms();
            strcpy(users[slot].login, name);
        }
    }
}

static void membership(int user, const char *command, const char *name) {
    const Route *route = &users[user].route;
    uint64_t bit = UINT64_C(1) << user;
    int index = find_group(name);
    if (strcmp(command, "CREATE") == 0) {
        if (index >= 0) {
            error(route, "GROUP_EXISTS");
            return;
        }
        index = find_group("");
        if (index < 0) {
            error(route, "GROUP_LIMIT");
            return;
        }
        strcpy(groups[index].name, name);
        groups[index].members = bit;
    } else if (index < 0) {
        error(route, "NO_GROUP");
        return;
    } else if (strcmp(command, "JOIN") == 0) {
        if (groups[index].members & bit) {
            error(route, "ALREADY_MEMBER");
            return;
        }
        groups[index].members |= bit;
    } else {
        if (!(groups[index].members & bit)) {
            error(route, "NOT_MEMBER");
            return;
        }
        leave(&groups[index], user);
    }
    char reply[64];
    snprintf(reply, sizeof(reply), "OK\t%s\t%s", command, name);
    send_to(route, reply);
}

static int compare_names(const void *left, const void *right) {
    return strcmp(*(const char *const *)left, *(const char *const *)right);
}

static void list_names(const Route *route, const char *command) {
    const char *names[MAX_USERS + MAX_GROUPS];
    size_t count = 0;
    if (strcmp(command, "USERS") == 0) {
        for (int i = 0; i < MAX_USERS; ++i) {
            if (users[i].login[0]) {
                names[count++] = users[i].login;
            }
        }
    } else {
        for (int i = 0; i < MAX_GROUPS; ++i) {
            if (groups[i].name[0]) {
                names[count++] = groups[i].name;
            }
        }
    }
    qsort(names, count, sizeof(names[0]), compare_names);
    char reply[FRAME_LIMIT + 1];
    int used = snprintf(reply, sizeof(reply), "OK\t%s\t", command);
    for (size_t i = 0; i < count; ++i) {
        used += snprintf(reply + used, sizeof(reply) - used, "%s%s", i ? ", " : "", names[i]);
    }
    send_to(route, reply);
}

static void deliver(int user, const char *command, const char *target, const char *text) {
    const Session *sender = &users[user];
    char event[TEXT_LIMIT + 2 * NAME_LIMIT + 16];
    if (strcmp(command, "DM") == 0) {
        int peer = find_user(target);
        if (peer < 0) {
            error(&sender->route, "NO_USER");
            return;
        }
        snprintf(event, sizeof(event), "DM\t%s\t%s", sender->login, text);
        if (send_to(&users[peer].route, event)) {
            send_to(&sender->route, "OK\tDM\t1");
        } else {
            error(&sender->route, "QUEUE_UNAVAILABLE");
        }
        return;
    }
    int index = find_group(target);
    if (index < 0) {
        error(&sender->route, "NO_GROUP");
        return;
    }
    uint64_t members = groups[index].members;
    if (!(members & (UINT64_C(1) << user))) {
        error(&sender->route, "NOT_MEMBER");
        return;
    }
    snprintf(event, sizeof(event), "GROUP\t%s\t%s\t%s", target, sender->login, text);
    int queued = 0, total = 0;
    for (int i = 0; i < MAX_USERS; ++i) {
        if (i != user && (members & (UINT64_C(1) << i))) {
            ++total;
            if (send_to(&users[i].route, event)) {
                ++queued;
            }
        }
    }
    char reply[64];
    snprintf(reply, sizeof(reply), "OK\tSEND\t%d\t%d", queued, total);
    send_to(&sender->route, reply);
}

static void handle(const Route *route, Frame *body) {
    char *fields[4];
    int count = split_fields(body, fields, 4);
    if (!count) {
        error(route, "BAD_FRAME");
        return;
    }
    const char *command = fields[0];
    int user = find_session(route);
    if (strcmp(command, "HELLO") == 0) {
        hello(route, user, count == 2 ? fields[1] : NULL);
        return;
    }
    if (user < 0) {
        error(route, "LOGIN_REQUIRED");
        return;
    }
    users[user].last_seen = now_ms();
    if (count == 1 && strcmp(command, "PING") == 0) {
        send_to(route, "PONG");
    } else if (count == 1 && strcmp(command, "QUIT") == 0) {
        drop(user);
        send_to(route, "OK\tQUIT");
    } else if (count == 1 && (!strcmp(command, "USERS") || !strcmp(command, "GROUPS"))) {
        list_names(route, command);
    } else if (!strcmp(command, "CREATE") || !strcmp(command, "JOIN") || !strcmp(command, "LEAVE")) {
        if (count != 2 || !valid_name(fields[1])) {
            error(route, "BAD_NAME");
        } else {
            membership(user, command, fields[1]);
        }
    } else if (!strcmp(command, "DM") || !strcmp(command, "SEND")) {
        if (count != 3 || !valid_name(fields[1]) || !valid_text(fields[2])) {
            error(route, "BAD_MESSAGE");
        } else {
            deliver(user, command, fields[1], fields[2]);
        }
    } else {
        error(route, "BAD_COMMAND");
    }
}

static int run(void) {
    zmq_pollitem_t item = {router, 0, ZMQ_POLLIN, 0};
    while (!stopping) {
        if (zmq_poll(&item, 1, 200) < 0) {
            if (zmq_errno() == EINTR) {
                continue;
            }
            return 1;
        }
        expire();
        if (!(item.revents & ZMQ_POLLIN)) {
            continue;
        }
        Frame id, body;
        if (receive_frame(router, &id) < 0) {
            return 1;
        }
        if (!id.more) {
            continue;
        }
        if (receive_frame(router, &body) < 0) {
            return 1;
        }
        bool extra = body.more;
        while (body.more) {
            if (receive_frame(router, &body) < 0) {
                return 1;
            }
        }
        Route route = {0};
        if (!id.size || id.size > sizeof(route.id)) {
            continue;
        }
        memcpy(route.id, id.data, id.size);
        route.size = id.size;
        if (extra) {
            error(&route, "BAD_FRAME");
        } else {
            handle(&route, &body);
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "Usage: chat-server [endpoint]\n");
        return 2;
    }
    Transport transport = {0};
    if (open_transport(&transport, ZMQ_ROUTER, argc == 2 ? argv[1] : default_endpoint) < 0) {
        return 1;
    }
    router = transport.socket;
    char address[512] = {0};
    size_t size = sizeof(address);
    int result = 1;
    if (zmq_getsockopt(router, ZMQ_LAST_ENDPOINT, address, &size) == 0) {
        printf("READY %s\n", address);
        fflush(stdout);
        result = run();
    }
    if (result) {
        fprintf(stderr, "Server: %s\n", zmq_strerror(zmq_errno()));
    }
    close_transport(&transport);
    return result;
}
