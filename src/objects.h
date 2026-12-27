/* Object library and placed instances, for creation mode.
 *
 * Two separate things live here and the split matters:
 *
 *   The LIBRARY is what the data directory offers. Each entry is a shape, a
 *   default size, a colour and the name of a texture. It is read-only once
 *   loaded and is shared by every instance.
 *
 *   The INSTANCES are what the player has placed in the world. Each points at a
 *   library index and carries its own position, scale, rotation and colour
 *   override. Deleting a library entry therefore cannot corrupt the world, and
 *   the world survives the library being reloaded.
 *
 * Instances are kept in a fixed capacity array rather than a linked list. The
 * count is small and bounded, and a flat array means iteration order is stable
 * and the selection code cannot be surprised by a reallocation.
 */
#ifndef OBJECTS_H
#define OBJECTS_H

#include "types.h"

#define objects_max_instances 256

/* Shapes the builder knows how to emit. Deliberately few: each one is a
   different triangle set, and a shape the builder cannot draw is a shape the
   panel would offer and then fail to place. */
typedef enum {
	shape_cube = 0,
	shape_pyramid,
	shape_sphere,
	shape_prism,	/* triangular prism, long axis along X */
	shape_count
} object_shape;

typedef struct {
	char name[64];
	char texture[128];
	object_shape shape;
	real32 size;			/* default edge length in world units */
	float  r, g, b;			/* swatch colour, 0..1 */
	bool   has_texture;
} object_def;

/* One placed object. The library index is an offset into the library array, so
   an instance stays valid as long as that entry exists. */
typedef struct {
	bool       used;
	int32      library_index;

	real32     x, z;			/* the ground plane is y=0, so only two are needed */
	real32     y;			/* height of the base, for props that float */
	real32     scale;		/* multiplier on the library size */
	real32     rotation;		/* radians about the vertical axis */

	/* Optional colour override. When set, the instance ignores the library
	   colour, which is how one library entry can give rise to several visibly
	   different objects without duplicating the definition. */
	bool       tint_set;
	float      r, g, b;
} object_instance;

/* Library storage. Fixed capacity so nothing reallocates under the renderer. */
typedef struct {
	object_def entries[64];
	int32      count;
} object_library;

typedef struct {
	object_instance items[objects_max_instances];
	int32 count;
} object_world;

/* Build a library with a few built in entries so the panel is never empty on
   a fresh checkout with no data directory. */
void object_library_defaults(object_library *lib);

/* Merge library files from a directory on top of the defaults. Files that fail
   to parse are reported and skipped rather than aborting, because one bad file
   in a data directory should not cost the player the rest of their content.
   Returns the number of entries added, or -1 if the directory does not exist. */
int32 object_library_load_dir(object_library *lib, const char *dir,
                              char *err, int err_len);

/* Parse one library file. Exposed for testing. Returns entries added. */
int32 object_library_parse(object_library *lib, const char *text,
                           char *err, int err_len);

/* Serialise the library back to the same text format, so a round trip can be
   checked and so the engine can save what it read. */
int32 object_library_serialize(const object_library *lib, char *out, int out_len);

/* World instance helpers. Placed returns the new index, or -1 when full. */
int32  object_world_place(object_world *world, const object_library *lib,
                          int32 library_index, real32 x, real32 z);
void   object_world_remove(object_world *world, int32 index);
void   object_world_clear(object_world *world);

/* Nearest placed object to a point, within max_distance, ignoring `skip`.
   Returns -1 when nothing qualifies. This is the basis of "click the thing you
   can see": it searches the XZ plane and ignores height, so clicking a tall
   object at its base still selects it. */
int32  object_world_pick(const object_world *world, real32 x, real32 z,
                         real32 max_distance, int32 skip);

/* World state text form, one instance per line, for saving and loading. */
int32  object_world_serialize(const object_world *world, const object_library *lib,
                              char *out, int out_len);
int32  object_world_parse(object_world *world, const object_library *lib,
                          const char *text, char *err, int err_len);

const char *object_shape_name(object_shape shape);
object_shape object_shape_from_name(const char *name);

#endif