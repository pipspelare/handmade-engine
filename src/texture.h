/* Texture images, shared by the GPU path and the software renderer.
 *
 * Deliberately free of any Vulkan include, so the software renderer and the
 * headless tests can use it without a device. */
#ifndef TEXTURE_H
#define TEXTURE_H

#include <stdint.h>

#include "types.h"

/* RGBA8, top row first, which is the order both renderers want. */
typedef struct {
	uint8 *pixels;
	uint32 width;
	uint32 height;
} texture_image;

/* Load an uncompressed 24 or 32 bit TGA. On failure returns false and writes a
   human readable reason into err, because a texture that silently failed to
   load shows up as a flat coloured object with nothing to indicate why. */
bool tga_load(const char *path, texture_image *out, char *err, int err_len);

void texture_free(texture_image *tex);

/* Wrapping nearest neighbour sample, used for panel previews. */
void texture_sample_nearest(const texture_image *tex, real32 u, real32 v,
                            uint8 *out_rgba);

#endif