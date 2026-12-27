/* Creation mode panel: the on screen library list and selection readout.
 *
 * Kept free of Vulkan so it can be tested headlessly. It emits plain coloured
 * triangles in clip space and main.cpp turns those into vk_vertex, which is the
 * same shape the HUD mode of the vertex shader already expects (it passes
 * positions straight through instead of projecting them).
 *
 * COORDINATES. Everything is written in pixels with the origin at the TOP LEFT,
 * which is how the panel is laid out and how a human thinks about a screen.
 * The conversion to clip space happens once, at the end, because Vulkan's NDC
 * has y pointing DOWN: the top of the screen is y = -1, not +1. Getting that
 * backwards produces a panel that renders mirrored vertically off the bottom of
 * the screen, which is obvious immediately and is why it is worth stating.
 *
 * There is no blending in the pipeline, so every quad here is opaque and the
 * panel paints its own background rather than tinting what is behind it.
 */
#ifndef PANEL_H
#define PANEL_H

#include "types.h"
#include "objects.h"

/* One coloured triangle in clip space. */
typedef struct {
	float x, y;
	float r, g, b;
} panel_vertex;

/* What the panel is showing. Passing the selection rather than reading globals
   keeps this a pure function of its inputs, which is what makes it testable. */
typedef struct {
	int32 selected_library;	/* index into the library, or -1 */
	int32 selected_object;	/* index into the world, or -1 */
	int32 object_count;		/* live placed objects, for the summary line */
} panel_state;

/* Build the panel. Returns the number of vertices written, which is always a
   multiple of three. Stops cleanly at max_vertices rather than overflowing. */
uint32_t panel_build(panel_vertex *out, uint32_t max_vertices,
                     uint32_t screen_width, uint32_t screen_height,
                     const object_library *lib,
                     const object_world *world,
                     const panel_state *state);

/* The 3x5 bitmap font, exposed so the tests can check that every glyph the
   panel can print is actually defined. NULL means the character has no glyph
   and is drawn as a blank. */
const char *panel_glyph(char c);

#endif