#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>

// std::mt19937 may return a 64-bit type. This one returns exactly 32 bits.
using Rng = std::independent_bits_engine<std::mt19937, 32, std::uint32_t>;

// Unlike assert(), stays on in release builds.
#define CHECK(condition)                                                          \
    do {                                                                          \
        if (!(condition)) {                                                       \
            std::fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #condition); \
            std::exit(1);                                                         \
        }                                                                         \
    } while (false)

#define RUN(test)                      \
    do {                               \
        test();                        \
        std::printf("ok %s\n", #test); \
        std::fflush(stdout);           \
    } while (false)
