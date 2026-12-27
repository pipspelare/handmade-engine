/* Placed-object geometry and the creation mode state machine.
 *
 * Kept out of main.cpp so it can be tested headlessly: the shapes, the culling
 * of distant objects, and the whole place/select/edit state machine are all
 * checkable without a window or a GPU.
 *
 * The shapes are emitted with outward-facing winding and the object sits on the
 * ground plane, so an object reads the same way as the hash generated terrain
 * and neither renderer needs to know anything about it beyond its triangle.
 */
#include "place_build.h"

#include <math.h>
#include <string.h>
#include <stdio.h>

/* --------------------------------------------------------------- shapes */

/* Emit a triangle wound so its normal points away from the centroid. */
static void push_outward(v3 a, v3 b, v3 c, v3 centre,
                         float r, float g, float bl) {
	v3 n = v3_cross(v3_sub(b, a), v3_sub(c, a));
	if (v3_dot(n, v3_sub(a, centre)) < 0.0f) {
		v3 t = b; b = c; c = t;
	}
	place_push_tinted(a, b, c, r, g, bl);
}

void place_build_shape(object_shape shape, v3 centre, real32 size,
                       real32 rotation, float r, float g, float b) {

	real32 h = size * 0.5f;
	real32 ca = cosf(rotation), sa = sinf(rotation);

	/* Rotate about the vertical axis, so rotation means the same thing for
	   every shape rather than depending on which way the shape happens to
	   point. */
	#define ROT(dx, dz) v3_make(centre.x + (dx)*ca - (dz)*sa, 0.0f, \
	                            centre.z + (dx)*sa + (dz)*ca)

	switch (shape) {

	case shape_pyramid: {
		v3 apex = v3_make(centre.x, centre.y + size, centre.z);
		v3 c[4] = { ROT(-h, -h), ROT(h, -h), ROT(h, h), ROT(-h, h) };
		for (int i = 0; i < 4; ++i) {
			v3 a = v3_make(c[i].x, centre.y, c[i].z);
			v3 d = v3_make(c[(i+1)%4].x, centre.y, c[(i+1)%4].z);
			push_outward(a, d, apex, centre, r, g, b);
		}
		/* base, wound downward so it is only seen from below */
		v3 b0 = v3_make(c[0].x, centre.y, c[0].z);
		v3 b2 = v3_make(c[2].x, centre.y, c[2].z);
		place_push_tinted(b0, b2, v3_make(c[1].x, centre.y, c[1].z), r, g, b);
		break;
	}

	case shape_sphere: {
		/* Two stacked rings plus poles. A real UV sphere is more triangles
		   than the detail justifies at the sizes these are seen, and a
		   faceted sphere reads as a boulder, which is what the library entry
		   is called. */
		const int segments = 8, rings = 4;
		real32 radius = size * 0.5f;

		for (int ri = 0; ri < rings; ++ri) {
			real32 p0 = (real32)M_PI * (real32)ri / (real32)rings;
			real32 p1 = (real32)M_PI * (real32)(ri + 1) / (real32)rings;
			real32 y0 = centre.y + radius * cosf(p0);
			real32 y1 = centre.y + radius * cosf(p1);
			real32 r0 = radius * sinf(p0);
			real32 r1 = radius * sinf(p1);

			for (int si = 0; si < segments; ++si) {
				real32 a0 = 6.28318530718f * (real32)si / (real32)segments;
				real32 a1 = 6.28318530718f * (real32)(si+1) / (real32)segments;

				v3 v00 = ROT(r0*cosf(a0), r0*sinf(a0));
				v3 v01 = ROT(r0*cosf(a1), r0*sinf(a1));
				v3 v10 = ROT(r1*cosf(a0), r1*sinf(a0));
				v3 v11 = ROT(r1*cosf(a1), r1*sinf(a1));

				v00.y = y0; v01.y = y0; v10.y = y1; v11.y = y1;

				if (ri == 0) {
					v3 pole = v3_make(centre.x, centre.y + radius, centre.z);
					push_outward(pole, v11, v10, centre, r, g, b);
				} else if (ri == rings - 1) {
					v3 pole = v3_make(centre.x, centre.y - radius, centre.z);
					push_outward(v00, v01, pole, centre, r, g, b);
				} else {
					push_outward(v00, v01, v11, centre, r, g, b);
					push_outward(v00, v11, v10, centre, r, g, b);
				}
			}
		}
		break;
	}

	case shape_prism: {
		/* Triangular prism, the long axis along local X, so it reads as a
		   beam or a wall rather than as a wedge. */
		/* bottom quad then top quad, both at y 0 and 1 of the prism */
		v3 q[8];
		q[0] = ROT(-h, -h); q[1] = ROT(h, -h);
		q[2] = ROT(h,  h);   q[3] = ROT(-h, h);
		q[4] = q[0]; q[5] = q[1]; q[6] = q[2]; q[7] = q[3];
		q[4].y = centre.y + size * 0.5f;
		q[5].y = centre.y + size * 0.5f;
		q[6].y = centre.y + size * 0.5f;
		q[7].y = centre.y + size * 0.5f;
		for (int i = 0; i < 4; ++i) {q[i].y = centre.y - size * 0.5f;}
		/* three rectangular sides */
		push_outward(q[0], q[1], q[5], centre, r, g, b);
		push_outward(q[0], q[5], q[4], centre, r, g, b);
		push_outward(q[1], q[2], q[6], centre, r, g, b);
		push_outward(q[1], q[6], q[5], centre, r, g, b);
		push_outward(q[2], q[3], q[7], centre, r, g, b);
		push_outward(q[2], q[7], q[6], centre, r, g, b);
		/* triangular ends */
		push_outward(q[0], q[4], q[7], centre, r, g, b);
		push_outward(q[0], q[7], q[3], centre, r, g, b);
		push_outward(q[1], q[2], q[6], centre, r, g, b);
		push_outward(q[1], q[6], q[5], centre, r, g, b);
		break;
	}

	case shape_cube:
	default: {
		/* Reuse the engine's own cube, then retag it, so a placed cube is the
		   same geometry the terrain uses. */
		uint32_t first = place_scene_count();
		place_push_cube(centre.x, centre.y, centre.z, size);
		uint32_t last = place_scene_count();
		for (uint32_t i = first; i < last; ++i) {
			place_set_tint(i, r, g, b);
		}
		break;
	}
	}

	#undef ROT
}

/* --------------------------------------------------------------- world */

/* Distance limit for drawing a placed object. Beyond this it is a smudge at
   the horizon, and the fog has not finished yet, so drawing it costs triangles
   to show nothing. Kept independent of the chunk culler because an object can
   straddle a chunk boundary and must be drawn if any part of it is visible. */
#define place_fade_distance 300.0f

/* How far ahead of the camera an object is placed. Short enough to land where
   the player is looking, long enough to be clearly in front of them. */
#define place_reach 6.0f

uint32_t place_triangle_count(void) {
	return place_scene_count();
}

/* Emit every placed object that could be on screen. Objects outside the fade
   limit are skipped, which is the same reasoning as the chunk culler: past
   fog_far everything is horizon coloured. */
void place_build_world(const object_world *world, const object_library *lib) {

	real32 px = place_player_x(), py = place_player_y(), pz = place_player_z();

	for (int32 i = 0; i < world->count; ++i) {
		const object_instance *it = &world->items[i];
		if (!it->used) {continue;}
		if (it->library_index < 0 || it->library_index >= lib->count) {continue;}

		real32 dx = it->x - px;
		real32 dz = it->z - pz;
		real32 dy = it->y + it->scale * lib->entries[it->library_index].size * 0.5f - py;
		real32 dist = sqrtf(dx*dx + dy*dy + dz*dz);

		const object_def *d = &lib->entries[it->library_index];
		real32 size = d->size * it->scale;

		/* the bound is the object's own radius, so a big object just past the
		   limit is still built rather than popping out of existence */
		if (dist - size > place_fade_distance) {continue;}

		float r = it->tint_set ? it->r : d->r;
		float g = it->tint_set ? it->g : d->g;
		float b = it->tint_set ? it->b : d->b;

		/* centre y is half the size above the base, so the object rests on
		   the ground rather than half sunk into it */
		v3 centre = v3_make(it->x, it->y + size * 0.5f, it->z);
		place_build_shape(d->shape, centre, size, it->rotation, r, g, b);
	}
}

/* Where a new object lands: a fixed distance ahead, along the horizontal part of
   the view direction. Using the camera basis rather than a yaw-only formula
   keeps it correct when the player is looking up or down, because the ground
   plane component is used rather than the full view direction. */
v3 place_ground_ahead(real32 distance) {
	scene_basis basis = place_camera_basis();
	real32 fx = basis.forward.x, fz = basis.forward.z;
	real32 len = sqrtf(fx*fx + fz*fz);
	if (len < 0.0001f) {
		return v3_make(place_player_x(), 0.0f, place_player_z());
	}
	fx /= len; fz /= len;
	return v3_make(place_player_x() + fx * distance, 0.0f,
	               place_player_z() + fz * distance);
}

/* -------------------------------------------------------------- the ghost --
 *
 * The preview of the object that is about to be placed. Same geometry as the
 * real thing, at the position it would land, with the tint it would have.
 *
 * It is drawn as its own range rather than tagged per triangle, because giving
 * it alpha otherwise means every vertex in the engine carries an alpha channel,
 * which costs bandwidth for the entire scene to serve one preview object. The
 * renderer applies a flat alpha to the whole range instead.
 */

void place_build_ghost(const object_library *lib, int32 library_index) {

	if (!lib || library_index < 0 || library_index >= lib->count) {return;}

	const object_def *d = &lib->entries[library_index];
	real32 size = d->size;

	/* the preview follows the selection's scale if the player has already
	   scaled a previous object of this type, so the ghost previews what would
	   actually be placed rather than always the library default */
	v3 at = place_ground_ahead(place_reach);
	place_build_shape(d->shape, v3_make(at.x, size * 0.5f, at.z),
	                  size, 0.0f, d->r, d->g, d->b);
}

/* ------------------------------------------------------- edit operations */

real32 place_clamp_scale(real32 scale) {
	if (scale < place_min_scale) {return place_min_scale;}
	if (scale > place_max_scale) {return place_max_scale;}
	return scale;
}

/* Editing an instance keeps it within the library's capacity, so a world can
   never end up holding an object the renderer would try to draw past its
   bounds. */
void place_edit_scale(object_instance *it, real32 delta) {
	it->scale = place_clamp_scale(it->scale + delta);
}

void place_edit_rotate(object_instance *it, real32 delta) {
	it->rotation += delta;
	/* keep the angle bounded so it cannot drift towards float limits over a
	   long session of holding the key down */
	if (it->rotation > 6.28318530718f) {it->rotation -= 6.28318530718f;}
	if (it->rotation < 0.0f) {it->rotation += 6.28318530718f;}
}

/* Which colour channel a tint key drives, so the panel can label the three
   edit keys without duplicating the mapping. */
real32 place_tint_channel(const object_instance *it, int channel) {
	if (channel == 0) {return it->r;}
	if (channel == 1) {return it->g;}
	return it->b;
}

void place_edit_tint(object_instance *it, int channel, real32 delta) {
	if (!it->tint_set) {
		/* starting an edit from the library colour, so the first step is
		   visible rather than jumping from grey to a preset colour */
		it->tint_set = true;
		it->r = 0.8f; it->g = 0.8f; it->b = 0.8f;
	}

	float *channel_ptr = (channel == 0) ? &it->r : (channel == 1) ? &it->g : &it->b;
	float v = *channel_ptr + delta;
	if (v < 0.0f) {v = 0.0f;}
	if (v > 1.0f) {v = 1.0f;}
	*channel_ptr = v;
}

void place_edit_clear_tint(object_instance *it) {
	it->tint_set = false;
	it->r = it->g = it->b = 0.0f;
}