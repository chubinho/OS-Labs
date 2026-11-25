#include "commands.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int read_float(const char *token, float *result)
{
    char *end;
    float value = strtof(token, &end);
    if (end == token || *end != '\0' || !isfinite(value)) {
        return 0;
    }
    *result = value;
    return 1;
}

static int read_natural(const char *token, int *result)
{
    char *end;
    errno = 0;
    long value = strtol(token, &end, 10);
    if (end == token || *end != '\0' || errno == ERANGE ||
        value < 1 || value > INT_MAX) {
        return 0;
    }
    *result = (int)value;
    return 1;
}

int read_commands(struct contracts *api, switch_fn change, void *state)
{
    char *line = NULL;
    size_t capacity = 0;
    ssize_t length;
    while ((length = getline(&line, &capacity, stdin)) >= 0) {
        const char *separator = " \t\r\n\v\f";
        char *save = NULL;
        char *args[5];
        size_t count = 0;

        if (memchr(line, '\0', (size_t)length) != NULL) {
            puts("Error: Invalid command");
            continue;
        }
        for (char *part = strtok_r(line, separator, &save);
             part && count < 5; part = strtok_r(NULL, separator, &save)) {
            args[count++] = part;
        }
        if (count == 0) {
            continue;
        }

        if (count == 1 && strcmp(args[0], "0") == 0 && change != NULL) {
            if (change(api, state) < 0) {
                puts("Error: Cannot switch implementation");
            }
        } else if (count == 4 && strcmp(args[0], "1") == 0) {
            float a, b, step;
            if (!read_float(args[1], &a) || !read_float(args[2], &b) ||
                !read_float(args[3], &step) || step <= 0.0f) {
                puts("Error: Expected finite A B and positive step");
                continue;
            }

            float result = api->integral(a, b, step);
            if (isnan(result)) {
                puts("Error: Step cannot advance the grid");
            } else {
                printf("%.9g\n", result);
            }
        } else if (count == 3 && strcmp(args[0], "2") == 0) {
            int a, b;
            if (!read_natural(args[1], &a) || !read_natural(args[2], &b)) {
                puts("Error: Expected two positive int values");
                continue;
            }
            printf("%d\n", api->gcf(a, b));
        } else {
            puts("Error: Invalid command");
        }
    }

    free(line);
    if (ferror(stdin) || !feof(stdin)) {
        perror("getline");
        return 1;
    }
    return 0;
}
