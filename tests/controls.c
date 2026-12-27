/* Controls contract: the arrows follow the view, so walking direction and
   camera facing must agree at every heading. Turning with Q/E must change
   which way you walk. */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>

static int failures = 0;
static void check(const char *w, int ok) {
    if (!ok) failures++;
    printf("  %-54s %s\n", w, ok ? "PASS" : "FAIL");
}

static game_state st(move_mode m, input_key k, real32 yaw, real32 dt) {
    game_state g = {}; input_state in = {};
    player_mode = m;
    g.angle_yaw = yaw;
    in.is_down[k] = true;
    update_game(&g, &in, NULL, dt);
    return g;
}

/* The world direction the camera is facing, found by sweeping candidate
   directions and keeping the one that lands closest to straight ahead in
   view space (view x near zero, view z negative). Derived from
   world_to_view, not from the movement code, so the two cannot agree by
   accident. Works at any heading, not just multiples of 90 degrees. */
static void facing(real32 yaw, real32 *fx, real32 *fz) {
    game_state g = {}; g.angle_yaw = yaw; g.player_y = 1.7f;
    real32 best_off = 1e9f; *fx = 0; *fz = 0;
    for (int i = 0; i < 3600; ++i) {
        real32 a = (real32)i * 0.0017453293f;      /* 0.1 degree steps */
        real32 dx = sinf(a), dz = cosf(a);
        v3 v = world_to_view(v3_make(dx * 10.0f, 1.7f, dz * 10.0f), &g);
        if (v.z >= 0.0f) continue;                 /* behind the camera */
        if (fabsf(v.x) < best_off) { best_off = fabsf(v.x); *fx = dx; *fz = dz; }
    }
}

static real32 dot2(real32 ax, real32 az, real32 bx, real32 bz) {
    return ax*bx + az*bz;
}

int main(void) {
    printf("UP WALKS WHERE THE CAMERA IS LOOKING\n");
    for (int h = 0; h < 8; ++h) {
        real32 yaw = (real32)h * 0.7853981634f;
        real32 fx, fz; facing(yaw, &fx, &fz);

        game_state g = st(move_grounded, key_w, yaw, 1.0f);
        real32 len = sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
        real32 ux = g.player_x / len, uz = g.player_z / len;
        char buf[96];
        snprintf(buf, sizeof buf, "yaw %3.0f: up walks (%.2f,%.2f), facing (%.0f,%.0f)",
                 yaw * 57.29578f, ux, uz, fx, fz);
        check(buf, fabsf(dot2(ux, uz, fx, fz) - 1.0f) < 0.001f);
    }

    printf("\nRIGHT WALKS 90 DEGREES RIGHT OF FORWARD\n");
    for (int h = 0; h < 8; ++h) {
        real32 yaw = (real32)h * 0.7853981634f;
        real32 fx, fz; facing(yaw, &fx, &fz);
        /* right is forward turned -90 degrees about Y */
        real32 rx = -fz, rz = fx;

        game_state g = st(move_grounded, key_d, yaw, 1.0f);
        real32 len = sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
        real32 ux = g.player_x / len, uz = g.player_z / len;
        char buf[96];
        snprintf(buf, sizeof buf, "yaw %3.0f: right walks (%.2f,%.2f), want (%.0f,%.0f)",
                 yaw * 57.29578f, ux, uz, rx, rz);
        check(buf, fabsf(dot2(ux, uz, rx, rz) - 1.0f) < 0.001f);
    }

    printf("\nS WALKS BACKWARDS, A WALKS LEFT\n");
    {
        real32 fx, fz; facing(0.0f, &fx, &fz);
        game_state g = st(move_grounded, key_s, 0.0f, 1.0f);
        real32 len = sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
        check("down is the opposite of forward",
              dot2(g.player_x/len, g.player_z/len, fx, fz) < -0.999f);
        g = st(move_grounded, key_a, 0.0f, 1.0f);
        len = sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
        check("left is the opposite of right",
              dot2(g.player_x/len, g.player_z/len, -fz, fx) < -0.999f);
    }

    printf("\nTURNING CHANGES WHERE YOU WALK\n");
    {
        game_state g = {}; input_state in = {};
        player_mode = move_grounded;
        /* yaw_speed is 1.1 rad/sec, so hold Q for exactly pi/2 / 1.1 */
        in.is_down[key_q] = true;
        update_game(&g, &in, NULL, 1.5707963f / 1.1f);
        in.is_down[key_q] = false;
        check("Q turns exactly 90 degrees", fabsf(g.angle_yaw - 1.5707963f) < 0.001f);

        real32 before[2] = {g.player_x, g.player_z};
        in.is_down[key_w] = true;
        update_game(&g, &in, NULL, 1.0f);
        in.is_down[key_w] = false;

        real32 fx, fz; facing(g.angle_yaw, &fx, &fz);
        check("after a 90 degree turn, up walks world -X not world -Z",
              fabsf((g.player_x - before[0]) + 6.0f) < 0.01f &&
              fabsf((g.player_z - before[1]) - 0.0f) < 0.01f);
        check("and that is the direction the camera faces", fx < -0.99f);
    }

    printf("\nAT THE SPAWN HEADING UP STILL WALKS AWAY FROM THE CAMERA\n");
    {
        game_state g = st(move_grounded, key_w, 0.0f, 1.0f);
        check("up is world -Z", fabsf(g.player_z + 6.0f) < 0.01f && fabsf(g.player_x) < 0.01f);
    }

    printf("\nFLY MODE STEERS THE SAME WAY\n");
    {
        for (int h = 0; h < 4; ++h) {
            real32 yaw = (real32)h * 0.7853981634f;
            real32 fx, fz; facing(yaw, &fx, &fz);
            game_state a = st(move_grounded, key_w, yaw, 1.0f);
            game_state b = st(move_fly,    key_w, yaw, 1.0f);
            char buf[96];
            snprintf(buf, sizeof buf, "yaw %3.0f: fly up matches grounded up", yaw*57.29578f);
            check(buf, fabsf(a.player_x - b.player_x) < 0.01f &&
                       fabsf(a.player_z - b.player_z) < 0.01f);
            real32 flen = sqrtf(b.player_x*b.player_x + b.player_z*b.player_z);
            check("  and it is still forward",
                  fabsf(dot2(b.player_x/flen, b.player_z/flen, fx, fz) - 1.0f) < 0.01f);
        }
        game_state g = st(move_fly, key_w, 0.0f, 1.0f);
        check("fly mode no longer remaps up onto X",
              fabsf(g.player_x) < 0.01f && g.player_z < -5.9f);
    }

    printf("\nWASD WALKS, ARROWS DO NOT, HEIGHT STILL PINNED\n");
    {
        int has_wasd = 0;
        for (int i = 0; i < key_count; ++i) {
            if (key_table[i] == XK_w || key_table[i] == XK_a ||
                key_table[i] == XK_s || key_table[i] == XK_d) has_wasd = 1;
        }
        check("W/A/S/D present in key_table", has_wasd);

        /* The arrows used to be the movement keys and are now reserved for the
           panel, so holding one must leave the player exactly where they were.
           Getting this wrong is silent: the player just seems unable to move. */
        game_state arrows = {}; input_state ain = {};
        player_mode = move_grounded;
        ain.is_down[key_up] = true; ain.is_down[key_down] = true;
        ain.is_down[key_left] = true; ain.is_down[key_right] = true;
        update_game(&arrows, &ain, NULL, 1.0f);
        check("arrows no longer move the player",
              arrows.player_x == 0.0f && arrows.player_z == 0.0f);

        /* F must remain the fly mode key and must NOT also enter creation
           mode. Entering creation mode suspends movement, which made F look
           like it had broken flying. */
        check("F is not in the input table (it stays the fly toggle)",
              input_key_from_keysym(XK_f) < 0);
        check("P is not in the input table (it stays the 2D pattern toggle)",
              input_key_from_keysym(XK_p) < 0);
        check("F1 maps to creation mode",
              input_key_from_keysym(XK_F1) == key_f1);

        check("grounded space cannot rise",
              st(move_grounded, key_space, 0.0f, 1.0f).player_y == ground_eye_height);
        check("fly space rises",
              st(move_fly, key_space, 0.0f, 1.0f).player_y > ground_eye_height);
    }

    printf("\nDIAGONALS STAY NORMALISED AND WASD DO NOT ROTATE\n");
    {
        game_state h = {}; input_state in = {};
        player_mode = move_grounded;
        in.is_down[key_w] = true; in.is_down[key_d] = true;
        update_game(&h, &in, NULL, 1.0f);
        real32 len = sqrtf(h.player_x*h.player_x + h.player_z*h.player_z);
        check("W+D length 6.0", len > 5.99f && len < 6.01f);
        game_state r = st(move_grounded, key_d, 0.0f, 1.0f);
        check("WASD change neither yaw nor pitch",
              r.angle_yaw == 0.0f && r.angle_pitch == 0.0f);
    }

    printf("\n%s (%d failures)\n", failures ? "FAILURES" : "ALL PASS", failures);
    return failures != 0;
}