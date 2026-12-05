#ifndef CONSOLE_H
#define CONSOLE_H

#include <pthread.h>
#include <stdint.h>

typedef enum {
    CMD_NONE, CMD_CREATE, CMD_REMOVE, CMD_EXEC, CMD_PING,
    CMD_HEARTBIT, CMD_EXIT, CMD_ERROR
} Action;

typedef struct {
    Action action;
    int32_t id;
    int32_t parameter;
    uint32_t count;
    int32_t *numbers;
    const char *error;
} Command;

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t available;
    pthread_t thread;
    Command next;
    int stop;
} Console;

int start_console(Console *console);
int take_command(Console *console, Command *command);
void stop_console(Console *console);

#endif
