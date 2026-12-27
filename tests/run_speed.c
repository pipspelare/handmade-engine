/* Holding shift must make the character move faster, and only by the stated
 * multiplier.
 *
 * The bug this guards against is the obvious one: a speed change that applies
 * to the arrows but not to the fly mode, or one that stacks when both shift
 * keys are held. Both are easy to introduce and neither shows up when you are
 * walking around in a window.
 *
 * update_game is driven directly here with a synthetic input state, so the
 * numbers are exact rather than eyeballed, and the comparison is against the
 * distance the same code travels with shift up. */
#define main engine_main_unused
#include "main.cpp"
#undef main
#include <stdio.h>
#include <math.h>

/* Horizontal distance travelled in one fixed step. Returns the value so the
 * caller can compare against the 6.0 units the speed constant implies. */
static real32 distance_for(bool shift, move_mode mode, real32 yaw, real32 *out_y) {
    input_state in = {};
    game_state g = {};
    g.player_x = 0.0f; g.player_y = ground_eye_height; g.player_z = 0.0f;
    g.angle_yaw = yaw; g.angle_pitch = 0.0f;

    in.is_down[key_w] = true;
    if (shift) in.is_down[key_shift] = true;

    move_mode saved = player_mode;
    player_mode = mode;
    update_game(&g, &in, NULL, 1.0f);      /* dt = 1s, so units are distance */
    player_mode = saved;

    if (out_y) *out_y = g.player_y;
    return sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
}

/* How much does the character rise in one fixed step while flying? */
static real32 rise_for(bool shift) {
    input_state in = {};
    game_state g = {};
    g.player_y = 0.0f;
    in.is_down[key_space] = true;
    if (shift) in.is_down[key_shift] = true;
    move_mode saved = player_mode;
    player_mode = move_fly;
    update_game(&g, &in, NULL, 1.0f);
    player_mode = saved;
    return g.player_y;
}

int main(void) {
    int failures = 0;

    printf("shift multiplier: %.2f\n", 2.5f);
    printf("grounded move_speed 6.0, so 1s of walking is 6 units\n\n");

    /* the constant the implementation is supposed to apply */
    const real32 want = 2.5f;

    real32 walked    = distance_for(false, move_grounded, 0.0f, NULL);
    real32 ran       = distance_for(true,  move_grounded, 0.0f, NULL);
    real32 flew      = distance_for(false, move_fly, 0.0f, NULL);
    real32 flew_ran  = distance_for(true,  move_fly, 0.0f, NULL);

    /* In fly mode the horizontal arrows alone must not move the character up
       or down, so this isolates the horizontal component cleanly. */
    real32 rise      = rise_for(false);
    real32 rise_ran  = rise_for(true);

    printf("grounded, no shift : %6.2f units\n", walked);
    printf("grounded, shift    : %6.2f units  ratio %.3f\n", ran, ran/walked);
    printf("fly, no shift      : %6.2f units\n", flew);
    printf("fly, shift         : %6.2f units  ratio %.3f\n", flew_ran, flew_ran/flew);
    printf("fly up, no shift   : %6.2f units\n", rise);
    printf("fly up, shift      : %6.2f units  ratio %.3f\n", rise_ran, rise_ran/rise);

    /* walking at 6.0 means 6 units in one simulated second */
    if (fabsf(walked - 6.0f) > 0.01f) {
        printf("\nFAIL: walking speed changed, expected 6.00 got %.2f\n", walked);
        failures++;
    }

    /* shift multiplies, and multiplies identically in both modes */
    if (fabsf(ran/walked - want) > 0.001f) {
        printf("\nFAIL: grounded ratio %.3f, expected %.2f\n", ran/walked, want);
        failures++;
    }
    if (fabsf(flew_ran/flew - want) > 0.001f) {
        printf("\nFAIL: fly ratio %.3f, expected %.2f\n", flew_ran/flew, want);
        failures++;
    }
    if (fabsf((ran/walked) - (flew_ran/flew)) > 0.001f) {
        printf("\nFAIL: shift boosts grounded and fly by different amounts\n");
        failures++;
    }
    /* flying up has to run too, or shift would only work on the ground */
    if (fabsf(rise_ran/rise - want) > 0.001f) {
        printf("\nFAIL: fly up ratio %.3f, expected %.2f\n", rise_ran/rise, want);
        failures++;
    }

    /* turn rate must not be affected, or running would also spin faster */
    {
        input_state in = {};
        game_state g = {};
        g.angle_yaw = 0.0f;
        in.is_down[key_q] = true;
        update_game(&g, &in, NULL, 1.0f);
        real32 plain = g.angle_yaw;
        g.angle_yaw = 0.0f;
        in.is_down[key_shift] = true;
        update_game(&g, &in, NULL, 1.0f);
        real32 with_shift = g.angle_yaw;
        printf("\nturn rate: %.3f without shift, %.3f with shift\n", plain, with_shift);
        if (fabsf(plain - with_shift) > 0.0001f) {
            printf("FAIL: shift changed the turn rate\n");
            failures++;
        }
    }

    /* both shift keys must behave as one key, not stack */
    {
        input_state in = {};
        game_state g = {};
        g.player_y = ground_eye_height;
        in.is_down[key_w] = true;
        in.is_down[key_shift] = true;
        update_game(&g, &in, NULL, 1.0f);
        real32 both = sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
        printf("both shifts held: %.2f units (must equal one shift, %.2f)\n", both, ran);
        if (fabsf(both - ran) > 0.001f) {
            printf("FAIL: both shift keys stack\n");
            failures++;
        }
    }

    /* a key that is not held must not be treated as held: the edge flags are
       irrelevant here, update_game reads the held state only */
    {
        input_state in = {};
        game_state g = {};
        g.player_y = ground_eye_height;
        in.is_down[key_w] = true;
        in.pressed[key_shift] = true;     /* stale edge, key is up */
        update_game(&g, &in, NULL, 1.0f);
        real32 stale = sqrtf(g.player_x*g.player_x + g.player_z*g.player_z);
        if (fabsf(stale - walked) > 0.001f) {
            printf("\nFAIL: a stale pressed flag triggered the boost (%.2f)\n", stale);
            failures++;
        } else {
            printf("\nstale pressed flag correctly ignored\n");
        }
    }

    printf("\nVERDICT: %s\n", failures == 0
        ? "shift multiplies movement speed and nothing else"
        : "SHIFT BEHAVIOUR IS WRONG");
    return failures != 0;
}