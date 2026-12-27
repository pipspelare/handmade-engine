/* Geometry emission and edit operations for placed objects.
 *
 * Split out of main.cpp so the shapes and the edit rules can be tested without
 * a window. The scene hooks are implemented in main.cpp next to the scene array,
 * and declared here, so this file needs no knowledge of the renderer's
 * internals beyond those four functions.
 */
#ifndef PLACE_BUILD_H
#define PLACE_BUILD_H

#include "types.h"
#include "vec.h"
#include "objects.h"

/* Camera basis, needed to place an object in front of the player. The same
   three-field struct main.cpp uses, declared once here so both agree. */
typedef struct { v3 forward, right, up; } scene_basis;

#define place_min_scale 0.25f
#define place_max_scale 8.0f
#define place_scale_step 0.25f
#define place_rotate_step 0.3926990817f   /* 22.5 degrees */
#define place_tint_step  0.05f

/* How far ahead of the camera a new object lands. */
#define place_reach 6.0f

/* Past this distance an object cannot affect a pixel, so it is not built. */
#define place_fade_distance 300.0f

/* --- implemented in main.cpp, next to the scene array --- */

void     place_push_tinted(v3 a, v3 b, v3 c,
                           float tint_r, float tint_g, float tint_b);
void     place_push_cube(real32 cx, real32 cy, real32 cz, real32 size);
void     place_set_tint(uint32_t triangle_index,
                        float tint_r, float tint_g, float tint_b);
uint32_t place_scene_count(void);

/* Player position and angles, read through accessors so this file does not need
   the game_state layout. main.cpp provides them. */
real32   place_player_x(void);
real32   place_player_y(void);
real32   place_player_z(void);
real32   place_yaw(void);
real32   place_pitch(void);

/* Camera basis, derived from world_to_view in main.cpp. */
scene_basis place_camera_basis(void);

/* --- implemented in place_build.c --- */

uint32_t place_triangle_count(void);

void place_build_shape(object_shape shape, v3 centre, real32 size,
                       real32 rotation, float r, float g, float b);

void place_build_world(const object_world *world, const object_library *lib);

/* Emit a ghost of the given library entry where a new object would land.
 *
 * Same geometry as the real thing, drawn as a separate range so the renderer
 * can give it alpha without every triangle in the engine carrying an alpha
 * channel. The shape is the one that will actually be placed, at the position
 * it would land at, so what you see is what you get. */
void place_build_ghost(const object_library *lib, int32 library_index);

v3 place_ground_ahead(real32 distance);

real32 place_tint_channel(const object_instance *it, int channel);
real32 place_clamp_scale(real32 scale);
void   place_edit_scale(object_instance *it, real32 delta);
void   place_edit_rotate(object_instance *it, real32 delta);
void   place_edit_tint(object_instance *it, int channel, real32 delta);
void   place_edit_clear_tint(object_instance *it);

#endif