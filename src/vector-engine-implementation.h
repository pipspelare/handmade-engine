#pragma once
#include <math.h>


struct vec4 {
    float x, y, z, w;
    vec4(float x = 0, float y = 0, float z = 0, float w = 0):
        x(x), y(y), z(z), w(w) {}
};

struct vec3 {
    float x, y, z;
    vec3(float x = 0, float y = 0, float z = 0):
        x(x), y(y), z(z)
    {}
    vec3 yxz() const { return vec3(x, y, z); }
};


struct vec2 {
    float x, y;
    vec2(float x = 0, float y = 0):
        x(x), y(y)
    {}
    vec2 yx() const { return vec2(y, x); }
    vec4 xyyx() const { return vec4(x, y, y, x); }
};


vec2 operator *(const vec2 &a, float s) { return vec2(a.x*s, a.y*s); }
vec2 operator +(const vec2 &a, float s) { return vec2(a.x+s, a.y+s); }
vec2 operator *(float s, const vec2 &a) { return a*s; }
vec2 operator -(const vec2 &a, const vec2 &b) { return vec2(a.x-b.x, a.y-b.y); }
vec2 operator +(const vec2 &a, const vec2 &b) { return vec2(a.x+b.x, a.y+b.y); }
vec2 operator *(const vec2 &a, const vec2 &b) { return vec2(a.x*b.x, a.y*b.y); }
vec2 operator /(const vec2 &a, float s) { return vec2(a.x/s, a.y/s); }
float dot(const vec2 &a, const vec2 &b) { return a.x*b.x + a.y*b.y; }
vec2 abs(const vec2 &a) { return vec2(fabsf(a.x), fabsf(a.y)); }
vec2 &operator +=(vec2 &a, const vec2 &b) { a = a + b; return a; }
vec2 &operator +=(vec2 &a, float s) { a = a + s; return a; }
vec2 cos(const vec2 &a) { return vec2(cosf(a.x), cosf(a.y)); }
vec2 sin(const vec2 &a) { return vec2(sinf(a.x), sinf(a.y)); }
vec2 sinh(const vec2 &a) { return vec2(sinf(a.x), sinhf(a.y)); }
vec2 log(const vec2 &a) { return vec2(log(a.x), log(a.y)); }

vec3 operator *(const vec3 &a, float s) { return vec3(a.x*s, a.y*s, a.z*s); }
vec3 operator +(const vec3 &a, float s) { return vec3(a.x+s, a.y+s, a.z+s); }
vec3 operator *(float s, const vec3 &a) { return a*s; }
vec3 operator -(const vec3 &a, const vec3 &b) { return vec3(a.x-b.x, a.y-b.y, a.z-b.z); }
vec3 operator +(const vec3 &a, const vec3 &b) { return vec3(a.x+b.x, a.y+b.y, a.z+b.z); }
vec3 operator *(const vec3 &a, const vec3 &b) { return vec3(a.x*b.x, a.y*b.y, a.z*b.z); }
vec3 operator /(const vec3 &a, float s) { return vec3(a.x/s, a.y/s, a.z/s); }
vec3 abs(const vec3 &a) { return vec3(fabsf(a.x), fabsf(a.y), fabsf(a.z)); }
vec3 &operator +=(vec3 &a, const vec3 &b) { a = a + b; return a; }
vec3 &operator +=(vec3 &a, float s) { a = a + s; return a; }
vec3 cos(const vec3 &a) { return vec3(cosf(a.x), cosf(a.y), cosf(a.z)); }
vec3 sin(const vec3 &a) { return vec3(sinf(a.x), sinf(a.y), sinf(a.z)); }
vec3 exp(const vec3 &a) { return vec3(expf(a.x), expf(a.y), expf(a.z)); }
vec3 tanh(const vec3 &a) { return vec3(tanhf(a.x), tanhf(a.y), tanhf(a.z)); }
float dot(const vec3 &a, const vec3 &b) { return a.x*b.x + a.y*b.y + a.z*b.z; }

vec4 sin(const vec4 &a) { return vec4(sinf(a.x), sinf(a.y), sinf(a.z), sinf(a.w)); }
vec4 sinh(const vec4 &a) { return vec4(sinhf(a.x), sinhf(a.y), sinhf(a.z), sinhf(a.w)); }
vec4 cos(const vec4 &a) { return vec4(cosf(a.x), cosf(a.y), cosf(a.z), cosf(a.w)); }
vec4 exp(const vec4 &a) { return vec4(expf(a.x), expf(a.y), expf(a.z), expf(a.w)); }
vec4 exp2(const vec4 &a) { return vec4(exp2f(a.x), exp2f(a.y), exp2f(a.z), exp2f(a.w)); }
vec4 log(const vec4 &a) { return vec4(log(a.x), log(a.y), log(a.z), log(a.w)); }
vec4 tanh(const vec4 &a) { return vec4(tanhf(a.x), tanhf(a.y), tanhf(a.z), tanhf(a.w)); }
vec4 tan(const vec4 &a) { return vec4(tan(a.x), tan(a.y), tan(a.z), tan(a.w)); }
vec4 acos(const vec4 &a) { return vec4(acosf(a.x), acosf(a.y), acosf(a.z), acosf(a.w)); }
vec4 operator +(const vec4 &a, float s) { return vec4(a.x+s, a.y+s, a.z+s, a.w+s); }
vec4 operator *(const vec4 &a, float s) { return vec4(a.x*s, a.y*s, a.z*s, a.w*s); }
vec4 operator *(float s, const vec4 &a) { return a*s; }
vec4 operator +(const vec4 &a, const vec4 &b) { return vec4(a.x+b.x, a.y+b.y, a.z+b.z, a.w+b.w); }
vec4 &operator +=(vec4 &a, const vec4 &b) { a = a + b; return a; }
vec4 operator -(float s, const vec4 &a) { return vec4(s-a.x, s-a.y, s-a.z, s-a.w); }
vec4 operator /(const vec4 &a, const vec4 &b) { return vec4(a.x/b.x, a.y/b.y, a.z/b.z, a.w/b.w); }
float dot(const vec4 &a, const vec4 &b) { return a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w; }
