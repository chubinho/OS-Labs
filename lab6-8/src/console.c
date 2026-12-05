#include "console.h"
#include "common.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int read_i32(char **cursor, int32_t *value)
{
    char *text = strtok_r(NULL, " \t\r\v\f", cursor);
    return text && parse_i32(text, value);
}

static Command parse_command(char *line)
{
    static const char spaces[] = " \t\r\v\f";
    Command command = {.action = CMD_ERROR, .error = "Invalid command"};
    char *cursor;
    char *name = strtok_r(line, spaces, &cursor);
    if (!name) {
        return (Command){0};
    }
    if (strcmp(name, "exit") == 0) {
        if (!strtok_r(NULL, spaces, &cursor)) {
            command.action = CMD_EXIT;
        }
        return command;
    }
    if (strcmp(name, "heartbit") == 0) {
        if (read_i32(&cursor, &command.parameter) && command.parameter > 0 &&
            !strtok_r(NULL, spaces, &cursor)) {
            command.action = CMD_HEARTBIT;
        }
        return command;
    }
    if (!read_i32(&cursor, &command.id)) {
        return command;
    }
    if (strcmp(name, "create") == 0) {
        char *parent = strtok_r(NULL, spaces, &cursor);
        command.parameter = -1;
        if ((!parent || parse_i32(parent, &command.parameter)) &&
            !strtok_r(NULL, spaces, &cursor)) {
            command.action = CMD_CREATE;
        }
        return command;
    }
    if (strcmp(name, "remove") == 0 || strcmp(name, "ping") == 0) {
        if (!strtok_r(NULL, spaces, &cursor)) {
            command.action = strcmp(name, "remove") == 0 ? CMD_REMOVE : CMD_PING;
        }
        return command;
    }
    if (strcmp(name, "exec") != 0) {
        return command;
    }

    int32_t count;
    command.action = CMD_EXEC;
    if (!read_i32(&cursor, &count) || count < 1 || count > MAX_NUMBERS ||
        (size_t)count > (strlen(cursor) + 1) / 2) {
        return command;
    }
    int32_t *numbers = malloc((size_t)count * sizeof *numbers);
    if (!numbers) {
        command.error = "Not enough memory";
        return command;
    }

    for (int32_t i = 0; i < count; ++i) {
        if (!read_i32(&cursor, &numbers[i])) {
            free(numbers);
            return command;
        }
    }
    if (strtok_r(NULL, spaces, &cursor)) {
        free(numbers);
        return command;
    }
    command.count = (uint32_t)count;
    command.numbers = numbers;
    return command;
}

static int push_command(Console *console, Command command)
{
    pthread_mutex_lock(&console->mutex);
    while (!console->stop && console->next.action != CMD_NONE) {
        pthread_cond_wait(&console->available, &console->mutex);
    }
    int accepted = !console->stop;
    if (accepted) {
        console->next = command;
    } else {
        free(command.numbers);
    }
    pthread_mutex_unlock(&console->mutex);
    return accepted;
}

int take_command(Console *console, Command *command)
{
    pthread_mutex_lock(&console->mutex);
    *command = console->next;
    console->next = (Command){0};
    pthread_cond_signal(&console->available);
    pthread_mutex_unlock(&console->mutex);
    return command->action != CMD_NONE;
}

static int submit_line(Console *console, char *line, size_t length, const char *error)
{
    if (error) {
        return push_command(console, (Command){.action = CMD_ERROR, .error = error});
    }
    if (length == 0) {
        return 1;
    }
    if (memchr(line, '\0', length)) {
        return push_command(console, (Command){.action = CMD_ERROR, .error = "Invalid command"});
    }
    line[length] = '\0';
    Command command = parse_command(line);
    if (command.action == CMD_NONE) {
        return 1;
    }
    return push_command(console, command) && command.action != CMD_EXIT;
}

static void *read_console(void *argument)
{
    Console *console = argument;
    const size_t limit = (size_t)MAX_NUMBERS * 12 + 128;
    char input[8192], *line = NULL;
    size_t length = 0, capacity = 0;
    const char *line_error = NULL;

    for (;;) {
        pthread_mutex_lock(&console->mutex);
        int stop = console->stop;
        pthread_mutex_unlock(&console->mutex);
        if (stop) {
            break;
        }

        struct pollfd fd = {STDIN_FILENO, POLLIN, 0};
        int ready = poll(&fd, 1, 25);
        if (ready == 0 || (ready < 0 && errno == EINTR)) {
            continue;
        }
        ssize_t size = ready < 0 ? -1 : read(STDIN_FILENO, input, sizeof input);
        if (size < 0 && errno == EINTR) {
            continue;
        }
        if (size <= 0) {
            if (size < 0) {
                perror("stdin");
                push_command(console, (Command){.action = CMD_ERROR, .error = "Cannot read stdin"});
            } else if (!submit_line(console, line, length, line_error)) {
                break;
            }
            push_command(console, (Command){.action = CMD_EXIT});
            break;
        }

        for (size_t begin = 0; begin < (size_t)size;) {
            const char *newline = memchr(input + begin, '\n', (size_t)size - begin);
            size_t end = newline ? (size_t)(newline - input) : (size_t)size;
            size_t part = end - begin;
            if (!line_error && part > limit - length) {
                line_error = "Input line is too long";
            }
            if (!line_error && length + part + 1 > capacity) {
                size_t next = capacity ? 2 * capacity : sizeof input + 1;
                if (next > limit + 1) {
                    next = limit + 1;
                }
                if (next < length + part + 1) {
                    next = length + part + 1;
                }
                char *grown = realloc(line, next);
                if (grown) {
                    line = grown;
                    capacity = next;
                } else {
                    line_error = "Not enough memory for input line";
                }
            }
            if (!line_error) {
                memcpy(line + length, input + begin, part);
                length += part;
            }
            if (!newline) {
                break;
            }
            if (!submit_line(console, line, length, line_error)) {
                goto finished;
            }
            length = 0;
            line_error = NULL;
            begin = end + 1;
        }
    }

finished:
    free(line);
    return NULL;
}

int start_console(Console *console)
{
    int error = pthread_mutex_init(&console->mutex, NULL);
    if (error == 0) {
        error = pthread_cond_init(&console->available, NULL);
        if (error == 0) {
            error = pthread_create(&console->thread, NULL, read_console, console);
            if (error == 0) {
                return 0;
            }
            pthread_cond_destroy(&console->available);
        }
        pthread_mutex_destroy(&console->mutex);
    }
    fprintf(stderr, "start console: %s\n", strerror(error));
    return -1;
}

void stop_console(Console *console)
{
    pthread_mutex_lock(&console->mutex);
    console->stop = 1;
    pthread_cond_signal(&console->available);
    pthread_mutex_unlock(&console->mutex);
    int error = pthread_join(console->thread, NULL);
    if (error) {
        fprintf(stderr, "pthread_join console: %s\n", strerror(error));
    }
    free(console->next.numbers);
    pthread_cond_destroy(&console->available);
    pthread_mutex_destroy(&console->mutex);
}
