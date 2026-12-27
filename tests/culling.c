/* Two things are checked here, and they are the two ways this culler could
 * have been wrong.
 *
 * 1. THE BASIS. The camera basis is extracted from world_to_view rather than
 *    re-derived, but an extraction can still be transposed. Each axis is fed
 *    back through world_to_view and must return the camera axis it came from,
 *    so a wrong sign or a transposed row shows up here as a large error rather
 *    than as missing terrain.
 *
 * 2. THE CULLING. No chunk whose geometry is actually on screen may be
 *    rejected. Ground truth is built from the chunk's real ground vertices at
 *    scene_ground_step spacing, NOT from the eight corners of its bounding box.
 *    That distinction matters: the first version of this test used box corners
 *    and reported 18526 wrongly culled chunks, all of them false alarms. A
 *    corner sitting 2.75 units in front of the camera satisfies the cone test
 *    because the cone is only 1.4 units wide at that depth, while none of the
 *    chunk's 64 actual ground vertices are anywhere near it. Bounding boxes
 *    reach the ground plane at their extremes and produce phantom visibility.
 *
 * Culling is also required to save real work, or the check above would pass
 * vacuously against a culler that rejects nothing.
 *
 * "Visible" here means on screen AND not already fully fogged. Both halves are
 * needed: geometry past fog_far is painted the exact horizon colour, identical
 * to the sky behind it, so the distance test is allowed to reject it and a
 * truth function that ignored fog would report the culler's best behaviour as
 * thousands of failures.
 */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>
#include <math.h>

/* Does any actual ground vertex of this chunk land on screen AND still within
   fog range? The fog condition matters as much as the cone one: beyond fog_far
   everything is painted the exact horizon colour, so it is identical to the sky
   behind it and cannot change a pixel. Rejecting those is the whole point of
   the distance test, so a truth function that ignores fog would report the
   best working part of the culler as thousands of failures. */
static int chunk_really_visible(const game_state *g, int32_t cx, int32_t cz) {
    scene_basis b = scene_camera_basis(g);
    v3 eye = v3_make(g->player_x, g->player_y, g->player_z);
    real32 ox = (real32)cx * scene_chunk_size, oz = (real32)cz * scene_chunk_size;

    for (real32 gx = 0.0f; gx < scene_chunk_size; gx += scene_ground_step) {
        for (real32 gz = 0.0f; gz < scene_chunk_size; gz += scene_ground_step) {
            v3 p = v3_make(ox + gx, 0.0f, oz + gz);
            v3 rel = v3_sub(p, eye);

            /* Visible only if not already fully fogged. This compares the
               vertex's OWN distance against fog_far. Subtracting the chunk
               radius here, the way the culler subtracts it from the distance
               to the chunk centre, would be wrong twice over: the radius is
               already accounted for in the centre-to-nearest-point relation
               the culler uses, and for one specific vertex the only thing that
               matters is whether that vertex is past the fog. */
            real32 dist = sqrtf(v3_dot(rel, rel));
            if (dist > fog_far) continue;

            real32 d = v3_dot(rel, b.forward);
            if (d < 0.0f) continue;
            if (fabsf(v3_dot(rel, b.right)) > g->view_tan_h * d) continue;
            if (fabsf(v3_dot(rel, b.up))    > g->view_tan_v * d) continue;
            return 1;
        }
    }
    return 0;
}

int main(void) {
    const real32 w = 1280.0f, h = 720.0f;
    const real32 tan_v = (h * 0.5f) / focal_length;
    const real32 tan_h = tan_v * (w / h);

    /* 1. basis round-trip */
    real32 worst = 0.0f;
    for (int pi = 0; pi <= 16; ++pi) {
        for (int yi = 0; yi < 16; ++yi) {
            game_state g = {};
            g.angle_yaw = -3.14f + 6.28f * (real32)yi / 16.0f;
            g.angle_pitch = -1.5f + 3.0f * (real32)pi / 16.0f;
            scene_basis b = scene_camera_basis(&g);
            v3 f = world_to_view(b.forward, &g);
            v3 r = world_to_view(b.right, &g);
            v3 u = world_to_view(b.up, &g);
            real32 e = fabsf(f.x) + fabsf(f.y) + fabsf(f.z + 1.0f)
                     + fabsf(r.x - 1.0f) + fabsf(r.y) + fabsf(r.z)
                     + fabsf(u.x) + fabsf(u.y - 1.0f) + fabsf(u.z);
            if (e > worst) worst = e;
        }
    }
    printf("worst basis round-trip error: %.2e\n", worst);

    /* 2. no visible chunk rejected */
    int wrong = 0, saved = 0, level_frames = 0;
    uint32_t max_kept = 0;

    for (int pi = 0; pi <= 16; ++pi) {
        real32 pitch = -1.55f + 3.1f * (real32)pi / 16.0f;
        for (int yi = 0; yi < 16; ++yi) {
            real32 yaw = -3.14159f + 6.28318f * (real32)yi / 16.0f;
            for (int pi2 = 0; pi2 < 3; ++pi2) {
                game_state g = {};
                g.player_x = -80.0f + 71.0f * (real32)pi2;
                g.player_z = 31.0f;
                g.player_y = ground_eye_height;
                g.angle_yaw = yaw;
                g.angle_pitch = pitch;
                g.view_tan_v = tan_v;
                g.view_tan_h = tan_h;

                g.cull_enabled = 0;
                build_scene(&g);
                uint32_t full_chunks = scene_chunks_built;

                g.cull_enabled = 1;
                build_scene(&g);
                if (scene_triangle_count > max_kept) max_kept = scene_triangle_count;

                if (fabsf(pitch) < 0.05f) {
                    level_frames++;
                    if (scene_chunks_built < full_chunks) saved++;
                }

                int32 pcx = (int32_t)floorf(g.player_x / scene_chunk_size);
                int32 pcz = (int32_t)floorf(g.player_z / scene_chunk_size);
                for (int dz = -scene_chunks_radius; dz <= scene_chunks_radius; ++dz) {
                    for (int dx = -scene_chunks_radius; dx <= scene_chunks_radius; ++dx) {
                        uint32_t f1 = 0, f2 = 0;
                        if (scene_chunk_visible(&g, pcx + dx, pcz + dz, &f1, &f2)) continue;
                        if (chunk_really_visible(&g, pcx + dx, pcz + dz)) wrong++;
                    }
                }
            }
        }
    }

    printf("chunks wrongly culled: %d\n", wrong);
    printf("peak triangles with culling on: %u of %d\n", max_kept, scene_max_triangles);
    printf("level-camera frames where culling saved work: %d of %d\n",
           saved, level_frames);

    int ok = (worst < 1e-4f) && (wrong == 0) && (saved > 0);
    printf("\nVERDICT: %s\n", ok
        ? "camera basis is exact and culling never removes visible geometry"
        : "CULLED SOMETHING VISIBLE");
    return !ok;
}