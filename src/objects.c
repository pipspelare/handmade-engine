/* Library and instance storage for creation mode. See objects.h for why the
   library and the placed instances are separate. */
#include "objects.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dirent.h>

/* ------------------------------------------------------------------ shapes */

static const char *shape_names[shape_count] = {
	"cube", "pyramid", "sphere", "prism"
};

const char *object_shape_name(object_shape shape) {
	if ((int)shape < 0 || (int)shape >= shape_count) {return "cube";}
	return shape_names[shape];
}

object_shape object_shape_from_name(const char *name) {
	for (int i = 0; i < shape_count; ++i) {
		if (strcmp(name, shape_names[i]) == 0) {return (object_shape)i;}
	}
	return shape_cube;
}

/* ----------------------------------------------------------------- library */

static void def_set(object_def *d, const char *name, object_shape shape,
                    real32 size, float r, float g, float b,
                    const char *texture) {

	memset(d, 0, sizeof *d);
	snprintf(d->name, sizeof d->name, "%s", name);
	d->shape = shape;
	d->size  = size;
	d->r = r; d->g = g; d->b = b;
	if (texture && texture[0]) {
		snprintf(d->texture, sizeof d->texture, "%s", texture);
		d->has_texture = true;
	}
}

void object_library_defaults(object_library *lib) {

	lib->count = 0;

	def_set(&lib->entries[lib->count++], "block",   shape_cube,    2.0f, 0.72f, 0.68f, 0.60f, NULL);
	def_set(&lib->entries[lib->count++], "pillar",  shape_prism,   2.5f, 0.55f, 0.58f, 0.66f, NULL);
	def_set(&lib->entries[lib->count++], "spire",   shape_pyramid, 3.0f, 0.80f, 0.45f, 0.35f, NULL);
	def_set(&lib->entries[lib->count++], "boulder", shape_sphere,  2.2f, 0.48f, 0.52f, 0.48f, NULL);
}

/* Whitespace separated fields on one line:
     name shape size r g b [texture]
   Lines starting with # are comments and blank lines are skipped. Everything
   after the name is optional, so a minimal line is just "name". */
int32 object_library_parse(object_library *lib, const char *text,
                           char *err, int err_len) {

	int32 added = 0;
	const char *line = text;

	while (*line) {
		const char *end = strchr(line, '\n');
		size_t len = end ? (size_t)(end - line) : strlen(line);

		char buf[256];
		if (len >= sizeof buf) {len = sizeof buf - 1;}
		memcpy(buf, line, len);
		buf[len] = '\0';

		/* strip a trailing carriage return so files written on Windows still
		   parse without the texture field picking up a stray \r */
		size_t n = strlen(buf);
		while (n > 0 && (buf[n-1] == '\r' || buf[n-1] == ' ' || buf[n-1] == '\t')) {
			buf[--n] = '\0';
		}

		char *cursor = buf;
		while (*cursor == ' ' || *cursor == '\t') {cursor++;}
		if (*cursor != '\0' && *cursor != '#') {

			char name[64] = {0};
			char shape[32] = "cube";
			char texture[128] = {0};
			float size = 1.0f, r = 0.8f, g = 0.8f, b = 0.8f;
			int fields = sscanf(cursor, "%63s %31s %f %f %f %f %127s",
			                    name, shape, &size, &r, &g, &b, texture);

			if (fields < 1) {
				if (err) snprintf(err, (size_t)err_len, "empty object name");
			} else if (lib->count >= (int32)(sizeof lib->entries / sizeof lib->entries[0])) {
				if (err) snprintf(err, (size_t)err_len,
				                  "library is full, cannot add '%s'", name);
			} else {
				object_shape sh = object_shape_from_name(shape);
				if (strcmp(object_shape_name(sh), shape) != 0) {
					/* an unknown shape silently becoming a cube would place
					   something the player did not ask for, so it is named */
					if (err) snprintf(err, (size_t)err_len,
					                  "unknown shape '%s' in '%s', using cube",
					                  shape, name);
				}
				def_set(&lib->entries[lib->count++], name, sh, size, r, g, b,
				        fields >= 7 ? texture : NULL);
				added++;
			}
		}

		if (!end) {break;}
		line = end + 1;
	}

	return added;
}

int32 object_library_load_dir(object_library *lib, const char *dir,
                              char *err, int err_len) {

	if (err && err_len > 0) {err[0] = '\0';}

	DIR *d = opendir(dir);
	if (!d) {
		if (err) snprintf(err, (size_t)err_len, "no data directory at %s", dir);
		return -1;
	}

	int32 added = 0;
	struct dirent *entry;
	while ((entry = readdir(d)) != NULL) {

		const char *dot = strrchr(entry->d_name, '.');
		if (!dot || strcmp(dot, ".objlib") != 0) {continue;}

		char path[512];
		snprintf(path, sizeof path, "%s/%s", dir, entry->d_name);

		FILE *f = fopen(path, "rb");
		if (!f) {continue;}

		char *text = NULL;
		long size = 0;
		if (fseek(f, 0, SEEK_END) == 0) {
			size = ftell(f);
			if (size > 0) {
				text = (char *)malloc((size_t)size + 1);
				if (text) {
					rewind(f);
					if (fread(text, 1, (size_t)size, f) != (size_t)size) {
						free(text); text = NULL;
					} else {
						text[size] = '\0';
					}
				}
			}
		}
		fclose(f);

		if (!text) {
			fprintf(stderr, "assets: cannot read %s\n", path);
			continue;
		}

		char parse_err[192] = {0};
		int32 n = object_library_parse(lib, text, parse_err, sizeof parse_err);
		free(text);

		if (parse_err[0]) {
			fprintf(stderr, "assets: %s: %s\n", path, parse_err);
		}
		added += n;
	}

	closedir(d);
	return added;
}

int32 object_library_serialize(const object_library *lib, char *out, int out_len) {

	int written = snprintf(out, (size_t)out_len, "# object library\n");
	for (int32 i = 0; i < lib->count && written < out_len; ++i) {
		const object_def *d = &lib->entries[i];
		written += snprintf(out + written, (size_t)(out_len - written),
		                    "%s %s %.3f %.3f %.3f %.3f%s%s\n",
		                    d->name, object_shape_name(d->shape), d->size,
		                    d->r, d->g, d->b,
		                    d->has_texture ? " " : "",
		                    d->has_texture ? d->texture : "");
	}
	return written;
}

/* ------------------------------------------------------------------- world */

void object_world_clear(object_world *world) {
	memset(world, 0, sizeof *world);
}

int32 object_world_place(object_world *world, const object_library *lib,
                         int32 library_index, real32 x, real32 z) {

	if (library_index < 0 || library_index >= lib->count) {return -1;}

	/* Reuse a slot freed by a deletion before growing, so a long session of
	   placing and deleting does not walk up to the cap and stop. */
	for (int32 i = 0; i < world->count; ++i) {
		if (!world->items[i].used) {
			object_instance *it = &world->items[i];
			memset(it, 0, sizeof *it);
			it->used = true;
			it->library_index = library_index;
			it->x = x; it->z = z; it->y = 0.0f;
			it->scale = 1.0f;
			return i;
		}
	}

	if (world->count >= objects_max_instances) {return -1;}

	object_instance *it = &world->items[world->count];
	memset(it, 0, sizeof *it);
	it->used = true;
	it->library_index = library_index;
	it->x = x; it->z = z;
	it->scale = 1.0f;
	return world->count++;
}

void object_world_remove(object_world *world, int32 index) {
	if (index < 0 || index >= world->count) {return;}
	if (!world->items[index].used) {return;}
	memset(&world->items[index], 0, sizeof world->items[index]);
}

int32 object_world_pick(const object_world *world, real32 x, real32 z,
                        real32 max_distance, int32 skip) {

	int32 best = -1;
	real32 best_d = max_distance;

	for (int32 i = 0; i < world->count; ++i) {
		if (i == skip) {continue;}
		const object_instance *it = &world->items[i];
		if (!it->used) {continue;}

		real32 dx = it->x - x, dz = it->z - z;
		real32 d = sqrtf(dx*dx + dz*dz);
		if (d < best_d) {best_d = d; best = i;}
	}
	return best;
}

/* instance line: x z y scale rotation library_index [tint]
   A tint of 1 1 1 with no flag is written as absent, so a file only carries
   tints that actually differ from the library colour. */
int32 object_world_serialize(const object_world *world, const object_library *lib,
                             char *out, int out_len) {

	(void)lib;
	int written = snprintf(out, (size_t)out_len, "# placed objects\n");
	for (int32 i = 0; i < world->count && written < out_len; ++i) {
		const object_instance *it = &world->items[i];
		if (!it->used) {continue;}

		written += snprintf(out + written, (size_t)(out_len - written),
		                    "%.3f %.3f %.3f %.3f %.4f %d",
		                    it->x, it->z, it->y, it->scale, it->rotation,
		                    it->library_index);
		if (it->tint_set) {
			written += snprintf(out + written, (size_t)(out_len - written),
			                    " %.3f %.3f %.3f 1", it->r, it->g, it->b);
		}
		written += snprintf(out + written, (size_t)(out_len - written), "\n");
	}
	return written;
}

int32 object_world_parse(object_world *world, const object_library *lib,
                         const char *text, char *err, int err_len) {

	if (err && err_len > 0) {err[0] = '\0';}

	int32 loaded = 0;
	const char *line = text;

	while (*line) {
		const char *end = strchr(line, '\n');
		size_t len = end ? (size_t)(end - line) : strlen(line);

		char buf[256];
		if (len >= sizeof buf) {len = sizeof buf - 1;}
		memcpy(buf, line, len);
		buf[len] = '\0';

		size_t n = strlen(buf);
		while (n > 0 && (buf[n-1] == '\r' || buf[n-1] == ' ' || buf[n-1] == '\t')) {
			buf[--n] = '\0';
		}

		char *cursor = buf;
		while (*cursor == ' ' || *cursor == '\t') {cursor++;}
		if (*cursor != '\0' && *cursor != '#') {

			double x = 0, z = 0, y = 0, scale = 1.0, rotation = 0.0;
			int library_index = -1;
			double tr = -1, tg = -1, tb = -1, ta = -1;

			int got = sscanf(cursor, "%lf %lf %lf %lf %lf %d %lf %lf %lf %lf",
			                 &x, &z, &y, &scale, &rotation, &library_index,
			                 &tr, &tg, &tb, &ta);

			if (got < 6) {
				fprintf(stderr, "world: skipping malformed line '%s'\n", cursor);
			} else if (library_index < 0 || library_index >= lib->count) {
				/* the library may have shrunk since this was saved. Refusing
				   is right: guessing an index would place the wrong shape. */
				fprintf(stderr,
				        "world: object references library entry %d which no longer "
				        "exists, skipping\n", library_index);
			} else {
				int32 idx = object_world_place(world, lib, library_index,
				                               (real32)x, (real32)z);
				if (idx < 0) {
					fprintf(stderr, "world: object limit reached, skipping\n");
					break;
				}
				object_instance *it = &world->items[idx];
				it->y = (real32)y;
				it->scale = (real32)scale;
				it->rotation = (real32)rotation;
				if (got >= 10 && ta > 0.0) {
					it->tint_set = true;
					it->r = (float)tr; it->g = (float)tg; it->b = (float)tb;
				}
				loaded++;
			}
		}

		if (!end) {break;}
		line = end + 1;
	}

	return loaded;
}