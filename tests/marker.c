/* The ground marker stands in for the character, which cannot be drawn in
   first person: it IS the camera, so it sits at the view origin. It is only
   useful if it is pinned to the character rather than the world, and only
   visible if it faces up. Also checks the pitch controls look the right
   way and do not roll the horizon. */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>

static int failures = 0;
static void check(const char *w, int ok) {
    if (!ok) failures++;
    printf("  %-52s %s\n", w, ok ? "PASS" : "FAIL");
}

static uint32_t marker_count(void) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < scene_triangle_count; ++i) if (scene[i].is_marker) n++;
    return n;
}

static void marker_centroid(const game_state *g, real32 *cx, real32 *cz) {
    real32 sx = 0, sz = 0, n = 0;
    for (uint32_t i = 0; i < scene_triangle_count; ++i) {
        if (!scene[i].is_marker) continue;
        const v3 vs[3] = {scene[i].a, scene[i].b, scene[i].c};
        for (int k = 0; k < 3; ++k) { sx += vs[k].x; sz += vs[k].z; n++; }
    }
    *cx = sx / n; *cz = sz / n;
}

/* lowest and highest y component among marker face normals */
static void marker_normals(real32 *min_y, real32 *max_y) {
    *min_y = 1e9f; *max_y = -1e9f;
    for (uint32_t i = 0; i < scene_triangle_count; ++i) {
        if (!scene[i].is_marker) continue;
        v3 nrm = v3_normalize(v3_cross(v3_sub(scene[i].b, scene[i].a),
                                      v3_sub(scene[i].c, scene[i].a)));
        if (nrm.y < *min_y) *min_y = nrm.y;
        if (nrm.y > *max_y) *max_y = nrm.y;
    }
}

/* screen Y of a world point. screen Y grows downward, centre is 300. */
static real32 screen_y(v3 w, game_state *g) {
    v3 v = world_to_view(w, g);
    real32 d = -v.z;
    if (d < 0.01f) return 1e9f;
    return 300.0f - focal_length * v.y / d;
}

int main(void) {
    game_state g = {};
    input_state in = {};
    g.player_x = 12.0f; g.player_z = -34.0f; g.player_y = ground_eye_height;

    build_scene(&g);
    printf("MARKER GEOMETRY\n");
    check("scene contains marker triangles", marker_count() > 0);
    check("marker is 32 ring quads * 2 + 4 spokes * 2 = 72 triangles",
          marker_count() == 72);

    real32 miny, maxy;
    marker_normals(&miny, &maxy);
    check("every marker face points UP (survives backface culling)", miny > 0.99f);

    real32 cx, cz;
    marker_centroid(&g, &cx, &cz);
    check("centred on the character, not the world origin",
          fabsf(cx - g.player_x) < 0.01f && fabsf(cz - g.player_z) < 0.01f);

    printf("\nMARKER FOLLOWS THE CHARACTER\n");
    in.is_down[key_right] = true;
    update_game(&g, &in, NULL, 1.0f);
    in.is_down[key_right] = false;
    build_scene(&g);
    marker_centroid(&g, &cx, &cz);
    check("after walking, the marker moved with the character",
          fabsf(cx - g.player_x) < 0.01f && fabsf(cz - g.player_z) < 0.01f);
    check("and is no longer at the original spot", fabsf(cx - 12.0f) > 5.0f);

    printf("\nMARKER IS INDEPENDENT OF CAMERA HEADING\n");
    real32 before_x, before_z;
    marker_centroid(&g, &before_x, &before_z);
    in.is_down[key_q] = true;
    update_game(&g, &in, NULL, 1.5f);
    in.is_down[key_q] = false;
    build_scene(&g);
    marker_centroid(&g, &cx, &cz);
    check("turning does not move the marker in world space",
          fabsf(cx - before_x) < 0.001f && fabsf(cz - before_z) < 0.001f);
    check("and it is still on the character", fabsf(cx - g.player_x) < 0.01f);

    printf("\nPITCH CONTROLS LOOK THE RIGHT WAY\n");
    {
        game_state h = {};
        h.player_y = ground_eye_height;
        v3 ahead = v3_make(0, 0, -40.0f);
        real32 y0 = screen_y(ahead, &h);

        input_state in2 = {};
        player_mode = move_grounded;
        in2.is_down[key_look_up] = true;
        update_game(&h, &in2, NULL, 0.4f);
        in2.is_down[key_look_up] = false;
        check("looking up pushes the ground down the screen",
              screen_y(ahead, &h) > y0);
        check("looking up does not move the character",
              h.player_x == 0.0f && h.player_z == 0.0f);

        game_state k = {};
        k.player_y = ground_eye_height;
        input_state in3 = {};
        player_mode = move_grounded;
        in3.is_down[key_look_down] = true;
        update_game(&k, &in3, NULL, 0.4f);
        in3.is_down[key_look_down] = false;
        check("looking down lifts the ground up the screen",
              screen_y(ahead, &k) < y0);
        check("pitch is clamped short of straight up or down",
              h.angle_pitch > -1.01f && h.angle_pitch < 1.01f);
    }

    printf("\nTHE HORIZON DOES NOT ROLL WHEN PITCHED\n");
    {
        /* The Vulkan view matrix used to be the transpose of world_to_view
           with column 0 frozen at its pitch-zero value, which rolled the
           whole world sideways. Equal screen height at equal distance either
           side of the view axis is the direct check. */
        for (int i = 0; i <= 8; ++i) {
            game_state m = {};
            m.player_y = ground_eye_height;
            m.angle_pitch = (real32)i * 0.125f;
            real32 yl = screen_y(v3_make(-100.0f, 0.0f, -100.0f), &m);
            real32 yr = screen_y(v3_make( 100.0f, 0.0f, -100.0f), &m);
            char buf[96];
            snprintf(buf, sizeof buf, "pitch %+.3f: horizon level (%.2f vs %.2f)",
                     m.angle_pitch, yl, yr);
            check(buf, fabsf(yl - yr) < 0.01f);
        }
    }

    printf("\nMARKER COLOUR\n");
    {
        float r = 0, gg = 0, b = 0;
        for (uint32_t i = 0; i < scene_triangle_count; ++i) {
            if (scene[i].is_marker) {
                scene_triangle_color(&scene[i], &r, &gg, &b);
                break;
            }
        }
        check("marker is amber, not lit blue grey",
              r > 0.99f && fabsf(gg - 170.0f/255.0f) < 0.01f
                    && fabsf(b - 40.0f/255.0f) < 0.01f);
    }

    printf("\nTRIANGLE BUDGET\n");
    check("marker did not push the scene over the cap",
          scene_triangle_count < scene_max_triangles);
    printf("  scene is %u of %d triangles\n", scene_triangle_count, scene_max_triangles);

    printf("\n%s (%d failures)\n", failures ? "FAILURES" : "ALL PASS", failures);
    return failures != 0;
}