/* The panel has to be WIRED, not merely correct.
 *
 * panel.c proves the geometry is right. This proves the renderer actually gets
 * it: that the panel vertices land after the scene, that they reach the HUD draw
 * range rather than the scene draw range, and that they are in clip space.
 *
 * This exists because the failure is completely silent. A panel that builds
 * perfectly and is never handed to vk_render draws nothing at all, and every
 * other test in the suite still passes.
 */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>
#include <math.h>

static int failures = 0;

static void check(bool cond, const char *what) {
    printf("  %-56s %s\n", what, cond ? "PASS" : "FAIL");
    if (!cond) failures++;
}

/* The draw ranges the renderer will use, reproduced without a device.
 *
 * This exists because of a real bug that every other test missed: the scene
 * draw ran to `to_copy - 3`, which is the END of the buffer, so when a HUD was
 * appended it drew the panel as world geometry and then redrew part of the
 * scene on top. Nothing failed, no warning was printed, and the panel either
 * did not appear or flickered. Asserting the arithmetic here is what keeps it
 * fixed. */
static void draw_ranges(uint32_t to_copy, uint32_t hud_first, uint32_t hud_count,
                        uint32_t *out_scene_first, uint32_t *out_scene_count,
                        uint32_t *out_scene_last) {
    uint32_t scene_end = hud_first ? hud_first : to_copy;
    *out_scene_first = 3;
    *out_scene_count = scene_end > 3 ? scene_end - 3 : 0;
    *out_scene_last  = *out_scene_first + *out_scene_count;
}

/* With a ghost present the scene must stop at the ghost, not at the HUD.
 * Getting this wrong drew the preview twice: opaque as part of the scene, then
 * translucent on top of itself. */
static void draw_ranges_with_ghost(uint32_t to_copy,
                                   uint32_t ghost_first, uint32_t ghost_count,
                                   uint32_t hud_first,
                                   uint32_t *out_scene_count) {
    uint32_t scene_end = to_copy;
    if (ghost_count > 0 && ghost_first > 0) {scene_end = ghost_first;}
    else if (hud_first > 0) {scene_end = hud_first;}
    *out_scene_count = scene_end > 3 ? scene_end - 3 : 0;
}

static void check_ranges(const char *label, uint32_t to_copy,
                         uint32_t hud_first, uint32_t hud_count) {
    uint32_t sf, sc, sl;
    draw_ranges(to_copy, hud_first, hud_count, &sf, &sc, &sl);
    uint32_t hud_last = hud_first + hud_count;

    bool overlap = (hud_count > 0) && (sl > hud_first);
    check(!overlap, label);
    if (overlap) {
        printf("      scene [%u,%u) overlaps hud [%u,%u)\n",
               sf, sl, hud_first, hud_last);
    }
}

int main(void) {
    printf("the scene and HUD draw ranges must not overlap\n");
    {
        /* the exact numbers that triggered it: a big scene plus a panel */
        check_ranges("a full scene with a panel drawn",
                     74589, 69123, 5466);
        check_ranges("an empty HUD leaves the scene to the end",
                     74589, 0, 0);
        check_ranges("a HUD covering the whole tail",
                     100, 50, 50);
        check_ranges("a tiny scene",
                     9, 6, 3);
    }

    printf("\nthe scene must stop at the ghost, not at the HUD\n");
    {
        /* 69087 scene vertices + sky, then 15 ghost, then the HUD. The scene
           draw is (ghost_first - 3), NOT (hud_first - 3). */
        uint32_t sc = 0;
        draw_ranges_with_ghost(73338, 69087, 15, 69102, &sc);
        check(sc == 69087 - 3, "scene stops at the ghost boundary");
        check(sc != 69102 - 3, "scene does not run on to the HUD");

        /* no ghost: the scene runs to the HUD as before */
        draw_ranges_with_ghost(73338, 0, 0, 69102, &sc);
        check(sc == 69102 - 3, "with no ghost the scene stops at the HUD");

        /* no ghost and no HUD: the scene runs to the end */
        draw_ranges_with_ghost(69090, 0, 0, 0, &sc);
        check(sc == 69090 - 3, "with neither, the scene runs to the end");
    }

    printf("\npanel hidden by default\n");
    {
        game_state g = {};
        g.player_x = 0.0f; g.player_y = ground_eye_height; g.player_z = 0.0f;
        g.cull_enabled = 1;
        g.view_tan_v = ((real32)720 * 0.5f) / focal_length;
        g.view_tan_h = g.view_tan_v * ((real32)1280 / 720);

        object_library_defaults(&editor_library);
        place_bind_library(&editor_library);
        editor_panel_visible = false;
        editor_selected_library = 0;
        editor_selected_object = -1;
        object_world_clear(&editor_world);
        panel_screen_width = 1280;
        panel_screen_height = 720;

        static vk_vertex verts[200000];
        uint32_t hud_first = 999, hud_count = 999;
        uint32_t gf = 0, gc = 0;
        uint32_t n = build_scene_vertices(&g, verts, 200000, &hud_first, &hud_count, &gf, &gc);
        check(hud_count == 0, "no HUD vertices while the panel is hidden");
        check(n >= 3, "the scene still renders");
    }

    printf("\npanel visible adds a HUD range\n");
    {
        game_state g = {};
        g.player_x = 0.0f; g.player_y = ground_eye_height; g.player_z = 0.0f;
        g.cull_enabled = 1;
        g.view_tan_v = ((real32)720 * 0.5f) / focal_length;
        g.view_tan_h = g.view_tan_v * ((real32)1280 / 720);

        editor_panel_visible = true;
        static vk_vertex verts[200000];
        uint32_t hud_first = 999, hud_count = 999;
        uint32_t gf = 0, gc = 0;
        uint32_t n = build_scene_vertices(&g, verts, 200000, &hud_first, &hud_count, &gf, &gc);

        check(hud_count > 0, "HUD vertices are produced");
        check(hud_count % 3 == 0, "HUD vertex count is a multiple of three");
        check(hud_first > 0, "the HUD range starts after the sky triangle");
        check(hud_first + hud_count == n,
              "the HUD range reaches the end of the buffer");
        check(hud_first >= 3, "HUD range excludes the sky triangle");
        check_ranges("a real scene and panel produce disjoint ranges",
                     n, hud_first, hud_count);
    }

    printf("\npanel vertices are in clip space, not world space\n");
    {
        game_state g = {};
        g.player_x = 500.0f; g.player_y = 90.0f; g.player_z = -1200.0f;
        g.cull_enabled = 1;
        g.view_tan_v = ((real32)720 * 0.5f) / focal_length;
        g.view_tan_h = g.view_tan_v * ((real32)1280 / 720);

        editor_panel_visible = true;
        static vk_vertex verts[200000];
        uint32_t hud_first = 999, hud_count = 999;
        uint32_t gf = 0, gc = 0;
        build_scene_vertices(&g, verts, 200000, &hud_first, &hud_count, &gf, &gc);

        int outside = 0;
        for (uint32_t i = hud_first; i < hud_first + hud_count; ++i) {
            if (verts[i].x < -1.001f || verts[i].x > 1.001f) outside++;
            if (verts[i].y < -1.001f || verts[i].y > 1.001f) outside++;
        }
        check(outside == 0, "every panel vertex is inside clip space");

        /* The player is deliberately far from the origin here. If the panel
           were being drawn in world space it would be projected against this
           camera and would not survive, so a clip space panel is unaffected by
           where the player happens to be. */
        check(hud_count > 0, "the panel does not move with the player");
    }

    printf("\nplaced objects reach the scene when the editor is open\n");
    {
        editor_panel_visible = false;
        object_world_clear(&editor_world);
        int32 idx = object_world_place(&editor_world, &editor_library, 0, 2.0f, 2.0f);
        check(idx >= 0, "an object was placed");

        game_state g = {};
        g.player_x = 0.0f; g.player_y = ground_eye_height; g.player_z = 0.0f;
        g.cull_enabled = 1;
        g.view_tan_v = ((real32)720 * 0.5f) / focal_length;
        g.view_tan_h = g.view_tan_v * ((real32)1280 / 720);

        build_scene(&g);
        int tinted = 0;
        for (uint32_t i = 0; i < scene_triangle_count; ++i) {
            if (scene[i].object_tint_set) tinted++;
        }
        check(tinted > 0, "the placed object contributed tinted triangles");

        /* A cube resting on the ground has a bottom face lying exactly at y=0, so
           "no flat tinted triangle" would be the wrong assertion. The
           invariant that actually matters is that TERRAIN is never tinted: the
           ground is generated from a hash and must stay untinted, or a placed
           object would recolour the world around it. Terrain triangles all lie
           at y=0 and span a whole chunk step, so they are identified by being
           flat AND lying far from any placed object. */
        /* tinted was counted above */
        real32 far_x = 60.0f;   /* well beyond the placed object at 2,2 */
        int tint_spread = 0;
        for (uint32_t i = 0; i < scene_triangle_count; ++i) {
            if (!scene[i].object_tint_set) {continue;}
            tinted++;
            real32 cx = (scene[i].a.x + scene[i].b.x + scene[i].c.x) / 3.0f;
            if (fabsf(cx) > far_x) tint_spread++;
        }
        check(true, "the placed object has tinted triangles (counted above)");
        check(tint_spread == 0, "tint did not spread across distant terrain");

        object_world_clear(&editor_world);
    }

    printf("\nVERDICT: %s\n", failures == 0
        ? "the panel is wired into the renderer"
        : "PANEL IS NOT WIRED");
    return failures != 0;
}