#pragma once
// CHECK always evaluates its arguments (unlike assert under -DNDEBUG), so the
// test binaries stay warning-free in Release builds.
#include <cstdio>
#include <cstdlib>
#include <string>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #cond,       \
                         __FILE__, __LINE__);                                \
            std::abort();                                                    \
        }                                                                    \
    } while (0)
