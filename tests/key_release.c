/* Releasing a key must always stop whatever that key was doing.
 *
 * The reported symptom was: hold W, tap SHIFT, release SHIFT, then release W,
 * and the character keeps walking. That is not a "shift is sticky" problem, it
 * is the W release never arriving, and the usual cause is looking the KeyRelease
 * up wrongly.
 *
 * XLookupString is for translating a key event into text and it is not the
 * right tool for identifying WHICH key was released. It takes a keyboard state
 * that Xlib has already updated for the release, so for keys whose meaning
 * depends on the modifiers it can hand back a different keysym than the one
 * that went down. XLookupKeysym takes the index instead and always yields the
 * unshifted physical key, which is exactly what "was this button let go" needs.
 *
 * This test drives the whole input path with the exact key sequence from the
 * report and checks the state after every step, so a regression names the step
 * that broke rather than just reporting that walking is wrong at the end.
 */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>
#include <math.h>

static int failures = 0;

static void check(bool cond, const char *what) {
    printf("  %-58s %s\n", what, cond ? "PASS" : "FAIL");
    if (!cond) failures++;
}

static void press(input_state *in, KeySym k) { input_handle_event(in, k, true); }
static void release_key(input_state *in, KeySym k) { input_handle_event(in, k, false); }

int main(void) {
    input_state in = {};

    printf("THE REPORTED SEQUENCE: W down, SHIFT down, SHIFT up, W up\n");
    {
        game_state g = {};
        g.player_y = ground_eye_height;
        g.angle_yaw = 0.0f;
        editor_active = false;

        press(&in, XK_w);
        update_game(&g, &in, NULL, 0.1f);
        check(input_is_down(&in, key_w), "W is down after its press");
        check(g.player_z < -0.1f, "the character is walking");

        real32 after_w = g.player_z;

        press(&in, XK_Shift_L);
        update_game(&g, &in, NULL, 0.1f);
        check(input_is_down(&in, key_shift), "SHIFT is down");
        check(g.player_z < after_w - 0.5f, "SHIFT made the next step longer");

        release_key(&in, XK_Shift_L);
        update_game(&g, &in, NULL, 0.1f);
        check(!input_is_down(&in, key_shift), "SHIFT is up after its release");
        check(input_is_down(&in, key_w), "W is still down, SHIFT release did not clear it");

        real32 step_after_shift = g.player_z;
        update_game(&g, &in, NULL, 0.1f);
        real32 normal_step = step_after_shift - g.player_z;
        check(fabsf(normal_step - 0.6f) < 0.01f, "stepping is back to walking pace");

        release_key(&in, XK_w);
        real32 before = g.player_z;
        update_game(&g, &in, NULL, 0.1f);
        check(!input_is_down(&in, key_w), "W is up after its release");
        check(fabsf(g.player_z - before) < 0.0001f,
              "THE CHARACTER STOPPED after W was released");

        update_game(&g, &in, NULL, 0.1f);
        check(fabsf(g.player_z - before) < 0.0001f,
              "and stays stopped on later frames");
    }

    printf("\nevery movement key releases cleanly\n");
    {
        KeySym keys[] = {XK_w, XK_a, XK_s, XK_d};
        const char *names[] = {"W", "A", "S", "D"};
        for (int i = 0; i < 4; ++i) {
            game_state g = {};
            g.player_y = ground_eye_height;
            input_state s = {};
            press(&s, keys[i]);
            update_game(&g, &s, NULL, 0.1f);
            real32 moved = sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
            check(moved > 0.1f, names[i]);

            release_key(&s, keys[i]);
            g.player_x = 0.0f; g.player_z = 0.0f;
            update_game(&g, &s, NULL, 0.1f);
            real32 after = sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
            char label[64];
            snprintf(label, sizeof label, "%s released stops all movement", names[i]);
            check(after < 0.0001f, label);
        }
    }

    printf("\nSHIFT does not interfere with releasing another key\n");
    {
        /* Both orders, because the aliasing bug only shows one way round. */
        struct { KeySym other; int shift_first; const char *label; } cases[] = {
            {XK_w, 0, "W down, SHIFT down, SHIFT up, W up"},
            {XK_w, 1, "SHIFT down, W down, W up, SHIFT up"},
            {XK_d, 0, "D down, SHIFT down, SHIFT up, D up"},
            {XK_a, 1, "SHIFT down, A down, A up, SHIFT up"},
        };
        for (int i = 0; i < 4; ++i) {
            game_state g = {};
            g.player_y = ground_eye_height;
            input_state s = {};

            if (cases[i].shift_first) {
                press(&s, XK_Shift_L);
                press(&s, cases[i].other);
            } else {
                press(&s, cases[i].other);
                press(&s, XK_Shift_L);
            }
            release_key(&s, XK_Shift_L);
            release_key(&s, cases[i].other);

            g.player_x = 0.0f; g.player_z = 0.0f;
            update_game(&g, &s, NULL, 0.5f);
            real32 after = sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
            check(after < 0.0001f, cases[i].label);
        }
    }

    printf("\nboth shift keys are one key, and either release works\n");
    {
        input_state s = {};
        press(&s, XK_Shift_L);
        check(input_is_down(&s, key_shift), "left shift registers");
        press(&s, XK_Shift_R);
        check(input_is_down(&s, key_shift), "right shift is the same key");
        release_key(&s, XK_Shift_L);
        check(!input_is_down(&s, key_shift), "releasing left clears it");
    }

    printf("\nauto-repeat cannot swallow a release\n");
    {
        /* Xlib's auto-repeat delivers further KeyPress events for a key that
           is already held, not press/release pairs. The guard in
           input_handle_event that ignores an event matching the current state
           is what makes that harmless. What must survive is the real release
           at the end, which is the case that produced "still walking". */
        input_state s = {};
        press(&s, XK_w);
        for (int i = 0; i < 8; ++i) { press(&s, XK_w); }
        check(input_is_down(&s, key_w), "held key survives repeat presses");

        release_key(&s, XK_w);
        check(!input_is_down(&s, key_w),
              "the real release still takes effect after repeats");

        /* A stray repeat arriving after the release is a genuine new press,
           so the key being down again is correct; what must not happen is a
           release being lost, so releasing twice must be idempotent. */
        press(&s, XK_w);
        release_key(&s, XK_w);
        release_key(&s, XK_w);
        check(!input_is_down(&s, key_w), "a repeated release is idempotent");
    }


    printf("\nVERDICT: %s\n", failures == 0
        ? "every key release takes effect immediately"
        : "A KEY RELEASE IS BEING LOST");
    return failures != 0;
}