/* "Equal amount of space in all directions": fog has to hide the edge of
   the loaded world no matter which way the character looks.

   The chunk grid is centred on the CHUNK the character is standing in, not
   on the character, so the guaranteed minimum reach is scene_chunk_size *
   scene_chunks_radius in every direction while the maximum is twice that.
   If fog has not finished by the minimum reach, the world edge shows up in
   some directions and not others. */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>
#include <math.h>

int main(void) {
    printf("fog finishes at %.0f units, guaranteed minimum chunk reach %.0f\n\n",
           fog_far, scene_chunk_size * scene_chunks_radius);

    real32 worst = 1e9f, worst_x = 0, worst_z = 0;
    int worst_dir = -1, bad = 0, samples = 0, budget_hits = 0;

    for (real32 x = -40.0f; x <= 40.0f; x += 2.7f) {
        for (real32 z = -40.0f; z <= 40.0f; z += 2.7f) {
            game_state g = {};
            g.player_x = x; g.player_z = z; g.player_y = ground_eye_height;
            build_scene(&g);
            samples++;
            if (scene_triangle_count >= scene_max_triangles) budget_hits++;

            for (int dir = 0; dir < 8; ++dir) {
                real32 a = (real32)dir * 0.7853981634f;   /* +Z is dir 0 */
                real32 dx = sinf(a), dz = cosf(a);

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

    int ok = (bad == 0) && (budget_hits == 0);
    printf("\nVERDICT: %s\n", ok
        ? "equal space in all directions - the world edge can never show"
        : "NOT equal - geometry runs out before the fog hides it");
    return !ok;
}