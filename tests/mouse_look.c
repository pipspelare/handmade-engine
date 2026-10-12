/* Mouse look drives the same two rotations as Q/E and R/V, so it has to
   agree with them on sign and has to obey the same pitch clamp.

   The pointer is pinned to the centre of the window, so the engine only
   ever sees relative deltas. Those deltas accumulate between simulation
   updates and are consumed exactly once, or a frame faster than the update
   rate would apply the same flick several times. */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>

static int failures = 0;
static void check(const char *w, int ok) {
    if (!ok) failures++;
    printf("  %-56s %s\n", w, ok ? "PASS" : "FAIL");
}

/* Feed a motion delta the way the event loop does, then run one update. */
static void drag(game_state *g, input_state *in, real32 dx, real32 dy, real32 dt) {
    /* signs copied from the MotionNotify case in the event loop */
    in->look_yaw   -= dx * mouse_sensitivity;
    in->look_pitch += dy * mouse_sensitivity;
    update_game(g, in, NULL, dt);
}

static real32 ground_y(game_state *g) {
    v3 v = world_to_view(v3_make(0, 0, -40), g);
    return 300.0f - focal_length * v.y / -v.z;
}

int main(void) {
    game_state g = {}; input_state in = {};
    g.player_y = ground_eye_height;

    printf("SIGNS MATCH THE KEYS\n");
    {
        /* drag right: yaw positive turns left, so turning right subtracts */
        g = (game_state){}; g.player_y = ground_eye_height;
        in = (input_state){};
        drag(&g, &in, +50.0f, 0.0f, 1.0f / 60.0f);
        check("dragging right turns right (yaw decreases)", g.angle_yaw < 0.0f);

        g = (game_state){}; g.player_y = ground_eye_height;
        in = (input_state){};
        drag(&g, &in, -50.0f, 0.0f, 1.0f / 60.0f);
        check("dragging left turns left (yaw increases)", g.angle_yaw > 0.0f);

        /* drag down: pitch positive looks down, and X11 y grows downward */
        g = (game_state){}; g.player_y = ground_eye_height;
        in = (input_state){};
        real32 y0 = ground_y(&g);
        drag(&g, &in, 0.0f, +40.0f, 1.0f / 60.0f);
        check("dragging down looks down (ground rises on screen)", ground_y(&g) < y0);
        check("  and pitch is positive", g.angle_pitch > 0.0f);

        g = (game_state){}; g.player_y = ground_eye_height;
        in = (input_state){};
        y0 = ground_y(&g);
        drag(&g, &in, 0.0f, -40.0f, 1.0f / 60.0f);
        check("dragging up looks up (ground falls on screen)", ground_y(&g) > y0);
        check("  and pitch is negative", g.angle_pitch < 0.0f);
    }

    printf("\nSENSITIVITY IS IN A USEFUL RANGE\n");
    {
        /* Mouse travel and key hold time are not comparable quantities, so
           this checks the per-flick increment instead: a 100 pixel nudge
           should be a fine aim correction, and a drag across the 900 pixel
           window should be roughly a quarter turn. */
        game_state a = {}; input_state ia = {};
        a.player_y = ground_eye_height;
        ia.look_yaw = -(real32)100 * mouse_sensitivity;
        update_game(&a, &ia, NULL, 1.0f / 60.0f);
        printf("  100 pixel nudge      : %.1f deg\n", fabsf(a.angle_yaw) * 57.29578f);
        check("a 100 pixel nudge is a fine aim correction, 5..30 deg",
              fabsf(a.angle_yaw) > 0.0873f && fabsf(a.angle_yaw) < 0.5236f);

        game_state b = {}; input_state ib = {};
        b.player_y = ground_eye_height;
        ib.look_yaw = -(real32)900 * mouse_sensitivity;   /* window width */
        update_game(&b, &ib, NULL, 1.0f / 60.0f);
        printf("  900 pixel full sweep : %.1f deg\n", fabsf(b.angle_yaw) * 57.29578f);
        check("a full window sweep is about a quarter turn, 90..160 deg",
              fabsf(b.angle_yaw) > 1.5708f && fabsf(b.angle_yaw) < 2.7925f);
    }

    printf("\nDELTAS ARE CONSUMED EXACTLY ONCE\n");
    {
        /* a flick that arrives between updates must be applied once, not
           once per update: the engine runs up to several updates per frame */
        game_state g1 = {}; input_state in1 = {};
        g1.player_y = ground_eye_height;
        in1.look_yaw = -0.5f;
        update_game(&g1, &in1, NULL, 1.0f / 60.0f);
        check("first update applies the whole delta", fabsf(g1.angle_yaw + 0.5f) < 1e-6f);
        check("and clears it", in1.look_yaw == 0.0f);

        game_state g2 = g1;
        update_game(&g2, &in1, NULL, 1.0f / 60.0f);
        check("a second update does not reapply it",
              fabsf(g2.angle_yaw - g1.angle_yaw) < 1e-6f);
    }

    printf("\nPITCH CLAMP APPLIES TO MOUSE FLICKS\n");
    {
        game_state g3 = {}; input_state in3 = {};
        g3.player_y = ground_eye_height;
        in3.look_pitch = 10.0f;          /* a huge flick down */
        update_game(&g3, &in3, NULL, 1.0f / 60.0f);
        check("clamped to the same limit as the keys", g3.angle_pitch <= 1.0001f);

        game_state g4 = {}; input_state in4 = {};
        g4.player_y = ground_eye_height;
        in4.look_pitch = -10.0f;
        update_game(&g4, &in4, NULL, 1.0f / 60.0f);
        check("and in the other direction too", g4.angle_pitch >= -1.0001f);
    }

    printf("\nMOUSE DOES NOT MOVE THE CHARACTER\n");
    {
        game_state g5 = {}; input_state in5 = {};
        g5.player_y = ground_eye_height;
        drag(&g5, &in5, 120.0f, -80.0f, 1.0f / 60.0f);
        check("position unchanged by a drag",
              g5.player_x == 0.0f && g5.player_z == 0.0f);
    }

    printf("\n%s (%d failures)\n", failures ? "FAILURES" : "ALL PASS", failures);
    return failures != 0;
}