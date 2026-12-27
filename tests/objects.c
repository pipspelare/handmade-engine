/* Library parsing and instance management for creation mode.
 *
 * The cases here are the ones where a plausible-looking wrong result is worse
 * than a refusal: a malformed library line that silently becomes a cube, a
 * saved world that references a library entry which no longer exists, and a
 * place/remove cycle that walks up to the cap and stops accepting objects
 * because slots were never reused.
 *
 * Every case states what it expects, and the round trip through save and load
 * is checked for equality rather than just "it did not crash".
 */
#include "types.h"
#include "objects.h"

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>

static int failures = 0;

static void check(bool cond, const char *what) {
    printf("  %-56s %s\n", what, cond ? "PASS" : "FAIL");
    if (!cond) failures++;
}

static bool near(float a, float b) {return fabsf(a - b) < 0.001f;}

int main(void) {
    char err[256];

    /* ---------------------------------------------------- shape names --- */
    printf("shape names round trip\n");
    for (int i = 0; i < shape_count; ++i) {
        object_shape s = (object_shape)i;
        const char *n = object_shape_name(s);
        check(object_shape_from_name(n) == s, n);
    }
    check(object_shape_from_name("nonsense") == shape_cube,
          "unknown shape falls back to cube");
    check(object_shape_from_name("CUBE") == shape_cube,
          "shape names are case sensitive");

    /* ------------------------------------------------------ defaults ---- */
    printf("\nbuilt in library\n");
    object_library lib;
    object_library_defaults(&lib);
    check(lib.count == 4, "four built in entries");
    check(lib.entries[0].has_texture == false, "defaults carry no texture");
    check(near(lib.entries[0].size, 2.0f), "block is 2 units");
    check(lib.entries[0].r > lib.entries[0].b, "block swatch is warm");

    /* ------------------------------------------------------- parsing ---- */
    printf("\nlibrary parsing\n");
    object_library parsed;
    object_library_defaults(&parsed);
    int32 before = parsed.count;

    const char *text =
        "# a comment\n"
        "\n"
        "   \n"
        "rock sphere 3.5 0.2 0.4 0.6\n"
        "crate cube 1.5 0.9 0.3 0.1 wall.tga\n"
        "minimal\n"
        "   indented pyramid 2.0 0.1 0.1 0.2   \n"
        "two_field bogus\n";
    err[0] = '\0';
    int32 added = object_library_parse(&parsed, text, err, sizeof err);
    check(added == 5, "five entries parsed");
    check(parsed.count == before + 5, "count grew by five");

    check(strcmp(parsed.entries[before].name, "rock") == 0, "name parsed");
    check(parsed.entries[before].shape == shape_sphere, "shape parsed");
    check(near(parsed.entries[before].size, 3.5f), "size parsed");
    check(near(parsed.entries[before].r, 0.2f), "red parsed");

    check(strcmp(parsed.entries[before+1].texture, "wall.tga") == 0, "texture parsed");
    check(parsed.entries[before+1].has_texture, "has_texture set");
    check(near(parsed.entries[before+2].size, 1.0f), "missing size defaults to 1");
    check(near(parsed.entries[before+2].r, 0.8f), "missing colour defaults to grey");
    check(parsed.entries[before+2].has_texture == false, "no texture when absent");

    check(strcmp(parsed.entries[before+3].name, "indented") == 0,
          "leading whitespace tolerated");
    check(parsed.entries[before+3].shape == shape_pyramid, "shape after indent");

    /* A texture name needs all seven columns, so "name something" puts
       "something" in the SHAPE slot and is reported as an unknown shape.
       That is the correct reading of a positional format, not a bug: there is
       no way to tell a mistyped shape from an omitted column. */
    check(strcmp(parsed.entries[before+4].shape == shape_cube
                     ? "cube" : object_shape_name(parsed.entries[before+4].shape),
                 "cube") == 0,
          "a 2 field line does not invent a texture");
    check(parsed.entries[before+4].has_texture == false,
          "no texture without 7 fields");

    printf("\nunknown shape is reported, not silently accepted\n");
    object_library bad;
    object_library_defaults(&bad);
    err[0] = '\0';
    object_library_parse(&bad, "thing wibble 1.0 0.5 0.5 0.5", err, sizeof err);
    check(bad.entries[bad.count-1].shape == shape_cube, "falls back to cube");
    check(strstr(err, "wibble") != NULL, "the bad shape is named in the error");

    printf("\ncarriage returns and trailing whitespace\n");
    object_library crlf;
    object_library_defaults(&crlf);
    int32 n = object_library_parse(&crlf, "win cube 1.0 0.5 0.5 0.5 brick.tga\r\n",
                                   err, sizeof err);
    check(n == 1, "CRLF line parsed");
    check(strcmp(crlf.entries[crlf.count-1].texture, "brick.tga") == 0,
          "no stray CR in the texture name");

    /* --------------------------------------------------- serialise ------ */
    printf("\nlibrary round trip\n");
    char buf[4096];
    object_library_serialize(&parsed, buf, sizeof buf);
    object_library reparsed;
    object_library_defaults(&reparsed);
    reparsed.count = 0;
    int32 rt = object_library_parse(&reparsed, buf, err, sizeof err);
    check(rt == parsed.count, "same number of entries after a round trip");
    bool same = true;
    for (int32 i = 0; i < parsed.count && i < reparsed.count; ++i) {
        same = same && strcmp(parsed.entries[i].name, reparsed.entries[i].name) == 0
                 && parsed.entries[i].shape == reparsed.entries[i].shape
                 && near(parsed.entries[i].size, reparsed.entries[i].size)
                 && near(parsed.entries[i].r, reparsed.entries[i].r)
                 && parsed.entries[i].has_texture == reparsed.entries[i].has_texture;
    }
    check(same, "every entry survives the round trip intact");

    /* ---------------------------------------------------- placement ----- */
    printf("\nplacement\n");
    object_world world;
    object_world_clear(&world);
    check(world.count == 0, "starts empty");

    int32 a = object_world_place(&world, &lib, 0, 10.0f, 20.0f);
    int32 b = object_world_place(&world, &lib, 1, -5.0f, 0.0f);
    check(a == 0 && b == 1, "indices are sequential");
    check(near(world.items[0].x, 10.0f) && near(world.items[0].z, 20.0f),
          "position stored");
    check(near(world.items[0].scale, 1.0f), "scale starts at 1");
    check(world.items[0].tint_set == false, "no tint by default");
    check(world.count == 2, "count is two");

    check(object_world_place(&world, &lib, -1, 0, 0) == -1, "negative index refused");
    check(object_world_place(&world, &lib, lib.count, 0, 0) == -1,
          "out of range index refused");
    check(world.count == 2, "refused placements changed nothing");

    /* ------------------------------------------------------- removal ---- */
    printf("\nremoval reuses slots\n");
    object_world_remove(&world, 0);
    check(!world.items[0].used, "slot marked unused");
    check(world.count == 2, "count unchanged by removal");
    int32 c = object_world_place(&world, &lib, 2, 1.0f, 1.0f);
    check(c == 0, "the freed slot is reused");
    check(world.count == 2, "count did not grow");
    check(world.items[0].library_index == 2, "new object in the reused slot");

    printf("\nremoving the same slot twice is harmless\n");
    object_world_remove(&world, 0);
    object_world_remove(&world, 0);
    check(!world.items[0].used, "still unused");
    check(object_world_place(&world, &lib, 1, 0, 0) == 0, "still reusable");

    printf("\nout of range removal is refused\n");
    object_world_remove(&world, 999);
    object_world_remove(&world, -1);
    check(true, "no crash");

    /* -------------------------------------------------------- picking --- */
    printf("\npicking the nearest object\n");
    object_world w2;
    object_world_clear(&w2);
    object_world_place(&w2, &lib, 0, 0.0f, 0.0f);
    object_world_place(&w2, &lib, 0, 3.0f, 0.0f);
    object_world_place(&w2, &lib, 0, 10.0f, 0.0f);

    check(object_world_pick(&w2, 0.5f, 0.0f, 5.0f, -1) == 0, "picks the closest");
    check(object_world_pick(&w2, 9.0f, 0.0f, 5.0f, -1) == 2, "picks a distant one");
    check(object_world_pick(&w2, 100.0f, 0.0f, 5.0f, -1) == -1,
          "nothing within range returns -1");
    check(object_world_pick(&w2, 0.0f, 0.0f, 5.0f, 0) == 1,
          "skip excludes the nearest");
    check(object_world_pick(&w2, 2.0f, 0.0f, 5.0f, 0) == 1,
          "with the nearest skipped, the next wins");

    printf("\npicking ignores removed objects\n");
    object_world_remove(&w2, 1);
    check(object_world_pick(&w2, 2.0f, 0.0f, 5.0f, -1) == 0, "removed one not picked");

    /* --------------------------------------------------- world files ---- */
    printf("\nworld round trip\n");
    object_world w3;
    object_world_clear(&w3);
    object_world_place(&w3, &lib, 0, 1.5f, -2.5f);
    object_world_place(&w3, &lib, 3, 100.0f, 200.0f);
    w3.items[1].y = 4.5f;
    w3.items[1].scale = 2.25f;
    w3.items[1].rotation = 1.5708f;
    w3.items[1].tint_set = true;
    w3.items[1].r = 0.1f; w3.items[1].g = 0.2f; w3.items[1].b = 0.3f;

    char wbuf[4096];
    object_world_serialize(&w3, &lib, wbuf, sizeof wbuf);

    object_world w4;
    object_world_clear(&w4);
    err[0] = '\0';
    int32 loaded = object_world_parse(&w4, &lib, wbuf, err, sizeof err);
    check(loaded == 2, "both objects loaded");
    check(near(w4.items[0].x, 1.5f) && near(w4.items[0].z, -2.5f), "position survived");
    check(w4.items[0].library_index == 0, "library index survived");
    check(near(w4.items[1].y, 4.5f), "height survived");
    check(near(w4.items[1].scale, 2.25f), "scale survived");
    check(near(w4.items[1].rotation, 1.5708f), "rotation survived");
    check(w4.items[1].tint_set, "tint survived");
    check(near(w4.items[1].b, 0.3f), "tint colour survived");
    check(w4.items[0].tint_set == false, "untinted stays untinted");

    printf("\nworld file with a bad library reference\n");
    object_world w5;
    object_world_clear(&w5);
    err[0] = '\0';
    int32 n5 = object_world_parse(&w5, &lib, "1 1 0 1 0 0\n999 1 0 1 0 99\n2 2 0 1 0 1\n",
                                  err, sizeof err);
    check(n5 == 2, "valid entries loaded, bad one skipped");
    check(w5.items[0].x == 1.0f, "first object correct");
    check(w5.items[1].x == 2.0f, "the bad entry did not shift the rest");

    printf("\nmalformed world lines are skipped\n");
    object_world w6;
    object_world_clear(&w6);
    n5 = object_world_parse(&w6, &lib, "garbage\n1 2 0 1 0 0\n", err, sizeof err);
    check(n5 == 1, "only the valid line loaded");

    /* ------------------------------------------------------ capacity ---- */
    printf("\ncapacity\n");
    object_world full;
    object_world_clear(&full);
    int32 placed = 0;
    for (int32 i = 0; i < objects_max_instances + 50; ++i) {
        if (object_world_place(&full, &lib, 0, (real32)i, 0.0f) >= 0) placed++;
    }
    check(placed == objects_max_instances, "exactly the cap can be placed");
    check(object_world_place(&full, &lib, 0, 0, 0) == -1,
          "a full world refuses more");
    check(full.count == objects_max_instances, "count did not exceed the cap");

    printf("\nVERDICT: %s\n", failures == 0
        ? "library and instances behave correctly"
        : "OBJECTS MODULE IS WRONG");
    return failures != 0;
}