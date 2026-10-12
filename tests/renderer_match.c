/* The GPU and the software rasteriser must agree on where every world point
   lands, or they are not showing the same world.

   vk_mat4_view used to be the TRANSPOSE of world_to_view, its translation
   dotted each ROW with the camera instead of picking one component out of
   each column, and column 0 held the pitch-zero value so pitch was ignored
   entirely. All three are invisible at the spawn heading of yaw=0 pitch=0,
   which is why this needs a sweep rather than a spot check. */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>

int main(void) {
    game_state g = {};
    g.player_x = 12.0f; g.player_y = 1.7f; g.player_z = -34.0f;

    float worst = 0.0f, w_yaw = 0.0f, w_pitch = 0.0f;
    int   cam_bad = 0;
    float m[16];

    for (int pi = -8; pi <= 8; ++pi) {
        for (int yi = -12; yi <= 12; ++yi) {
            float pitch = (float)pi * 0.125f;
            float yaw   = (float)yi * 0.25f;
            g.angle_yaw = yaw; g.angle_pitch = pitch;

            vk_mat4_view(m, g.player_x, g.player_y, g.player_z, yaw, pitch);

            /* the camera itself must land on the view origin, or the world
               slides as you turn */
            v3 cam = world_to_view(v3_make(g.player_x, g.player_y, g.player_z), &g);
            if (fabsf(cam.x) > 1e-4f || fabsf(cam.y) > 1e-4f || fabsf(cam.z) > 1e-4f) cam_bad++;

            for (int t = 0; t < 500; ++t) {
                float x = (float)(t % 25) * 5.0f - 60.0f;
                float y = (float)(t / 25 % 10) * 1.7f;
                float z = (float)(t / 5 % 25) * 5.0f - 60.0f;

                v3 want = world_to_view(v3_make(x, y, z), &g);
                float gx = m[0]*x + m[4]*y + m[8] *z + m[12];
                float gy = m[1]*x + m[5]*y + m[9] *z + m[13];
                float gz = m[2]*x + m[6]*y + m[10]*z + m[14];

                float e = sqrtf((gx-want.x)*(gx-want.x) + (gy-want.y)*(gy-want.y)
                              + (gz-want.z)*(gz-want.z));
                if (e > worst) { worst = e; w_yaw = yaw; w_pitch = pitch; }
            }
        }
    }

    printf("vk_mat4_view against world_to_view\n");
    printf("  yaw -3..3 rad, pitch -1..1 rad, 500 points each\n");
    printf("  largest disagreement: %.8f units (at yaw %.2f, pitch %.2f)\n",
           worst, w_yaw, w_pitch);
    printf("  camera failed to land on the view origin: %d of 289\n", cam_bad);

    int ok = worst < 1e-4f && cam_bad == 0;
    printf("\nVERDICT: %s\n", ok ? "the two renderers agree exactly"
                                : "the two renderers DISAGREE - different worlds");
    return !ok;
}