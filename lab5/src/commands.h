#ifndef COMMANDS_H
#define COMMANDS_H

struct contracts {
    float (*integral)(float, float, float);
    int (*gcf)(int, int);
};

typedef int (*switch_fn)(struct contracts *api, void *state);
int read_commands(struct contracts *api, switch_fn change, void *state);

#endif
