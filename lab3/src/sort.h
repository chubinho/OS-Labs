#ifndef SORT_H
#define SORT_H

#include <stddef.h>

int parallel_sort(int *array, int *scratch, size_t count, unsigned limit,
                  int verbose, unsigned hold_seconds, unsigned *peak);

#endif
