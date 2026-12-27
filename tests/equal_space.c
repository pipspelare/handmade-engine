/* "Equal amount of space in all directions": fog has to hide the edge of
   the loaded world no matter which way the character looks.
 *
   The chunk grid is centred on the CHUNK the character is standing in, not
   on the character, so the guaranteed minimum reach is scene_chunk_size *
   scene_chunks_radius in every direction while the maximum is one chunk more.
   If fog has not finished by the minimum reach, the world edge shows up in
   some directions and not others.

   Culling makes this subtler than it looks. The camera only ever has geometry
   in the directions it is actually pointing at, so probing eight headings from
   one fixed orientation measures the cull, not the world. Each heading here
   therefore aims the camera at that heading first, so what gets measured is
   "how far can you see when you look this way", which is the property that
   actually has to hold.

   It also has to hold while culling is ON, because that is how the engine
   runs. So this test would catch culling that is too aggressive, which is the
   new way this can break: not missing geometry from the budget, missing it
   from the frustum test. */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>
#include <math.h>

int main(void) {
    printf("fog finishes at %.0f units, guaranteed minimum chunk reach %.0f\n",
           fog_far, scene_chunk_size * scene_chunks_radius);

    /* Same cone the engine uses: focal_length in pixels over a 1280x720 window. */
    const real32 w = 1280.0f, h = 720.0f;
    const real32 tan_v = (h * 0.5f) / focal_length;
    const real32 tan_h = tan_v * (w / h);

    real32 worst = 1e9f, worst_x = 0, worst_z = 0;
    int worst_dir = -1, bad = 0, samples = 0, budget_hits = 0;
    uint32_t max_tris = 0, max_chunks = 0;

    for (real32 x = -40.0f; x <= 40.0f; x += 2.7f) {
        for (real32 z = -40.0f; z <= 40.0f; z += 2.7f) {
            for (int dir = 0; dir < 8; ++dir) {
                real32 a = (real32)dir * 0.7853981634f;   /* +Z is dir 0 */
                real32 dx = sinf(a), dz = cosf(a);

                game_state g = {};
                g.player_x = x; g.player_z = z; g.player_y = ground_eye_height;

                /* At pitch 0 the camera looks along (-sin(yaw), 0, -cos(yaw)),
                   so this yaw makes it face the heading being probed. */
                g.angle_yaw = atan2f(-dx, -dz);
                g.cull_enabled = 1;
                g.view_tan_v = tan_v;
                g.view_tan_h = tan_h;

                build_scene(&g);
                samples++;
                if (scene_triangle_count >= scene_max_triangles) budget_hits++;
                if (scene_triangle_count > max_tris) max_tris = scene_triangle_count;
                if (scene_chunks_built > max_chunks) max_chunks = scene_chunks_built;

                real32 reach = 0.0f;
                for (uint32_t i = 0; i < scene_triangle_count; ++i) {
                    const v3 vs[3] = {scene[i].a, scene[i].b, scene[i].c};
                    for (int k = 0; k < 3; ++k) {
                        real32 rx = vs[k].x - x, rz = vs[k].z - z;
                        real32 along = rx*dx + rz*dz;
                        real32 perp  = fabsf(rx*dz - rz*dx);
                        if (along > 0.0f && perp < 3.0f && along > reach) reach = along;
                    }
                }
                if (reach < worst) { worst = reach; worst_x = x; worst_z = z; worst_dir = dir; }
                if (reach < fog_far) bad++;
            }
        }
    }

    static const char *names[8] = {"+Z","+Z+X","+X","+X-Z","-Z","-Z-X","-X","-X+Z"};
    printf("sampled %d positions x 8 headings = %d rays\n", samples, samples * 8);
    printf("shortest reach seen: %.1f units at (%.1f,%.1f) heading %s\n",
           worst, worst_x, worst_z, names[worst_dir]);
    printf("directions ending before the fog hides them: %d\n", bad);
    printf("positions that hit the triangle cap: %d\n", budget_hits);
    printf("peak triangles with culling on: %u of %d (%.0f%%)\n",
           max_tris, scene_max_triangles, 100.0 * max_tris / scene_max_triangles);
    printf("peak chunks surviving culling: %u of %u\n", max_chunks, scene_chunks_total);

    int ok = (bad == 0) && (budget_hits == 0);
    printf("\nVERDICT: %s\n", ok
        ? "equal space in all directions - the world edge can never show"
        : "NOT equal - geometry runs out before the fog hides it");
    return !ok;
}