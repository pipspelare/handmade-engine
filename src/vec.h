/* Vector helpers, shared by main.cpp and place_build.c.
 *
 * These were three static functions inside main.cpp. place_build.c needs the
 * same operations and duplicating them would mean two definitions that could
 * drift, so they live here. main.cpp keeps using them unchanged: same names,
 * same signatures, same behaviour.
 */
#ifndef VEC_H
#define VEC_H

#include "types.h"

#include <math.h>

typedef struct { real32 x, y, z; } v3;

static inline v3 v3_make(real32 x, real32 y, real32 z) {
	v3 r; r.x = x; r.y = y; r.z = z; return r;
}

static inline v3 v3_sub(v3 a, v3 b) {
	return v3_make(a.x - b.x, a.y - b.y, a.z - b.z);
}

static inline v3 v3_cross(v3 a, v3 b) {
	return v3_make(a.y*b.z - a.z*b.y,
	               a.z*b.x - a.x*b.z,
	               a.x*b.y - a.y*b.x);
}

static inline real32 v3_dot(v3 a, v3 b) {
	return a.x*b.x + a.y*b.y + a.z*b.z;
}

static inline v3 v3_normalize(v3 a) {
	real32 len = sqrtf(a.x*a.x + a.y*a.y + a.z*a.z);
	if (len < 0.000001f) {return v3_make(0, 0, 0);}
	return v3_make(a.x/len, a.y/len, a.z/len);
}

#endif