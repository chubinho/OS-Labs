#include "commands.h"

#include <dlfcn.h>
#include <stdio.h>

static const char *const paths[] = {
    "./build/libimpl1" LIBEXT,
    "./build/libimpl2" LIBEXT
};

struct loader {
    void *handle;
    unsigned current;
};

static void *resolve(void *handle, const char *name)
{
    dlerror();
    void *address = dlsym(handle, name);
    const char *error = dlerror();
    if (error != NULL) {
        fprintf(stderr, "%s: %s\n", name, error);
        return NULL;
    }
    return address;
}

static int close_library(void *handle)
{
    if (dlclose(handle) != 0) {
        fprintf(stderr, "dlclose: %s\n", dlerror());
        return -1;
    }
    return 0;
}

static int open_library(struct contracts *api, struct loader *state, unsigned index)
{
    void *candidate = dlopen(paths[index], RTLD_NOW | RTLD_LOCAL);
    if (candidate == NULL) {
        fprintf(stderr, "%s: %s\n", paths[index], dlerror());
        return -1;
    }

    void *integral = resolve(candidate, "SinIntegral");
    void *gcf = resolve(candidate, "GCF");
    if (integral == NULL || gcf == NULL) {
        close_library(candidate);
        return -1;
    }
    struct contracts next = {
        __extension__ (float (*)(float, float, float))integral,
        __extension__ (int (*)(int, int))gcf,
    };

    if (state->handle != NULL && close_library(state->handle) < 0) {
        close_library(candidate);
        return -1;
    }
    *api = next;
    state->handle = candidate;
    state->current = index;
    return 0;
}

static int switch_library(struct contracts *api, void *data)
{
    struct loader *state = data;
    if (open_library(api, state, 1 - state->current) < 0) {
        return -1;
    }
    printf("Implementation: %u\n", state->current + 1);
    return 0;
}

int main(void)
{
    struct loader state = {0};
    struct contracts api;
    if (open_library(&api, &state, 0) < 0) {
        return 1;
    }

    int result = read_commands(&api, switch_library, &state);
    if (close_library(state.handle) < 0) {
        return 1;
    }
    return result;
}
