#pragma once
#include <stdint.h>
#include <time.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define COUNTER_FREQUENCY 1000000000ULL

uint64_t performance_counter(uint64_t *clock) {

        struct timespec ts;

        if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
                fprintf(stderr, "clock_gettime failed: %s\n", strerror(errno));
		*clock = 0;
                return *clock;
        }

        *clock = (uint64_t)ts.tv_sec * COUNTER_FREQUENCY + (uint64_t)ts.tv_nsec;
	return *clock;
}
