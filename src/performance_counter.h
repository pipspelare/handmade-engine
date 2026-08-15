#pragma once
#include <stdint.h>
#include <time.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define internal static
#define uint64 uint64_t
#define uint32 uint32_t
#define uint8 uint8_t
#define COUNTER_FREQUENCY 1000000000ULL

internal uint64 performance_counter(uint64 *clock) {

        struct timespec ts;

        if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
                fprintf(stderr, "clock_gettime failed: %s\n", strerror(errno));
		*clock = 0;
                return *clock;
        }

        *clock = (uint64)ts.tv_sec * COUNTER_FREQUENCY + (uint64)ts.tv_nsec;
	return *clock;
}
