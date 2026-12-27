/* The engine's scalar types, in one place.
 *
 * These were previously declared at the top of main.cpp. texture.h needs them
 * and is included by files that do not include main.cpp, so they cannot stay
 * local to one translation unit. Identical definitions, just hoisted: the
 * typedefs and their widths are unchanged.
 */
#ifndef TYPES_H
#define TYPES_H

#include <stdint.h>

typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;

typedef int8_t int8;
typedef int16_t int16;
typedef int32_t int32;
typedef int64_t int64;

typedef float real32;
typedef double real64;

#endif