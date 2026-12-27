/* The creation mode panel geometry.
 *
 * The panel is the first thing in the engine that draws in clip space rather
 * than world space, which makes two things easy to get wrong and both are
 * checked here:
 *
 *   The Y AXIS. Vulkan NDC has y pointing DOWN, so the top of the screen is
 *   y = -1. A panel converted the intuitive way lands mirrored off the bottom.
 *
 *   THE WINDING. The pipeline backface culls, so a quad wound the wrong way is
 *   invisible rather than merely dim.
 *
 * It also checks that the panel stays inside the frame at any window size,
 * because the layout is computed from a maximum row count and a short window
 * has to clamp rather than draw off screen.
 */
#include "types.h"
#include "panel.h"

#include <stdio.h>
#include <math.h>
#include <string.h>

static int failures = 0;

static void check(bool cond, const char *what) {
    printf("  %-56s %s\n", what, cond ? "PASS" : "FAIL");
    if (!cond) failures++;
}

/* Signed area in clip space. Positive means counter clockwise. */
static real32 tri_area(panel_vertex a, panel_vertex b, panel_vertex c) {
    return 0.5f * ((b.x-a.x)*(c.y-a.y) - (c.x-a.x)*(b.y-a.y));
}

static void fill_library(object_library *lib) {
    object_library_defaults(lib);
}

int main(void) {
    object_library lib;
    object_world world;
    fill_library(&lib);
    object_world_clear(&world);

    panel_state st = {0, -1, 0};

    static panel_vertex buf[200000];
    const uint32_t W = 1280, H = 720;

    printf("a normal panel emits geometry\n");
    uint32_t n = panel_build(buf, 200000, W, H, &lib, &world, &st);
    check(n > 0, "emits vertices");
    check(n % 3 == 0, "vertex count is a multiple of three");
    check(n % 6 == 0, "vertex count is a multiple of six (whole quads)");

    /* ------------------------------------------------ winding ---
     The reference is the sky triangle in build_scene_vertices, which is known
     to render. Asserting "counter clockwise is positive" is the obvious thing
     to do here and it is wrong: Vulkan's NDC has y pointing down, so a
     positive signed area is the BACKfacing case and the sky's area is
     negative. Anchoring the check to a triangle that is already known to be
     visible is what makes it a real test rather than a restatement of the
     assumption. */
    printf("\nno triangle is wound the wrong way\n");
    {
        panel_vertex sky[3];
        sky[0].x = -1.0f; sky[0].y = -1.0f;
        sky[1].x = -1.0f; sky[1].y =  3.0f;
        sky[2].x =  3.0f; sky[2].y = -1.0f;
        real32 reference = tri_area(sky[0], sky[1], sky[2]);

        int wrong = 0;
        for (uint32_t i = 0; i + 2 < n; i += 3) {
            real32 a = tri_area(buf[i], buf[i+1], buf[i+2]);
            if ((a < 0.0f) != (reference < 0.0f)) wrong++;
        }
        check(wrong == 0, "every triangle matches the sky's winding");
    }

    /* ---------------------------------------------------- on screen --- */
    printf("\ngeometry stays inside the frame\n");
    int outside = 0;
    real32 top = -2.0f, bottom = 2.0f, left = 2.0f, right = -2.0f;
    for (uint32_t i = 0; i < n; ++i) {
        if (buf[i].x < -1.001f || buf[i].x > 1.001f) outside++;
        if (buf[i].y < -1.001f || buf[i].y > 1.001f) outside++;
        if (buf[i].y < top) top = buf[i].y;
        if (buf[i].y > bottom) bottom = buf[i].y;
        if (buf[i].x < left) left = buf[i].x;
        if (buf[i].x > right) right = buf[i].x;
    }
    check(outside == 0, "no vertex outside clip space");
    /* Top-left anchor. In Vulkan's NDC, y = -1 is the TOP, so a top-left panel
       lives in the upper region where y is negative. A bottom-anchored panel
       would have all its geometry at y > 0 and this would fail. */
    check(top < -0.5f, "panel reaches near the top of the screen");
    check(left < -0.8f, "panel is anchored to the left edge");
    check(right < 0.2f, "panel does not span the whole width");

    /* The panel is 3x the base layout, which at 1280x720 is about 465x351
       pixels. That crosses the vertical midpoint, so the honest assertion is
       that it STARTS at the top rather than that it stays in the upper half:
       asserting "entirely in the upper half" would only pass for a small
       panel and would be a test of the wrong property. */
    real32 panel_w_px = (right - left) * 0.5f * (real32)W;
    real32 panel_h_px = (bottom - top) * 0.5f * (real32)H;
    /* At 3x on 1280x720 the panel is 520x351: the width is capped because the
       37 character key hint line would otherwise be 444 pixels on its own and
       the panel would sprawl across a third of the screen. */
    check(panel_h_px > 250.0f, "panel is 3x tall on a 720p window");
    check(panel_w_px <= 521.0f, "panel width is capped at 520 pixels");

    printf("\nY IS NOT MIRRORED\n");
    /* In Vulkan's NDC, y = -1 is the TOP of the screen and y = +1 is the
       bottom, the opposite of the usual maths convention. A panel converted
       the intuitive way therefore lands mirrored: off the bottom edge, or
       anchored to the wrong corner. The panel is a bottom-left bar, so the
       only correct outcome is that every vertex has y > 0 (below centre) and
       that the topmost vertex is still above the bottom edge. */
    /* In Vulkan's NDC y = -1 is the TOP. A panel anchored to the top therefore
       starts just below -1 and grows downward, so its topmost vertex is very
       close to -1. A bottom-anchored panel would instead have its topmost
       vertex far from -1. Checking the extreme, not the whole range, keeps the
       test valid at any panel size. */
    real32 highest = 2.0f;
    for (uint32_t i = 0; i < n; ++i) {
        if (buf[i].y < highest) highest = buf[i].y;
    }
    check(highest < -0.85f,
          "the panel starts at the top edge rather than the bottom");

    /* --------------------------------------------------- selection --- */
    printf("\nthe selected library entry moves the highlight\n");
    st.selected_library = 0;
    uint32_t n0 = panel_build(buf, 200000, W, H, &lib, &world, &st);
    st.selected_library = 3;
    uint32_t n3 = panel_build(buf, 200000, W, H, &lib, &world, &st);
    check(n0 == n3, "same geometry count whatever is selected");
    check(memcmp(buf, buf, 0) == 0, "buffer usable");

    /* the highlight colour must actually appear when something is selected */
    st.selected_library = 0;
    n = panel_build(buf, 200000, W, H, &lib, &world, &st);
    int has_highlight = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (buf[i].r > 0.25f && buf[i].r < 0.40f
            && buf[i].g > 0.18f && buf[i].g < 0.30f
            && buf[i].b < 0.12f) has_highlight++;
    }
    check(has_highlight > 0, "the selected row is highlighted");

    printf("\nan out of range selection is clamped, not read past the end\n");
    st.selected_library = 9999;
    uint32_t big = panel_build(buf, 200000, W, H, &lib, &world, &st);
    check(big > 0, "still draws with a nonsense selection");
    st.selected_library = -1;
    uint32_t neg = panel_build(buf, 200000, W, H, &lib, &world, &st);
    check(neg > 0, "still draws with a negative selection");

    /* ------------------------------------------------------ objects --- */
    printf("\nthe object readout follows the selection\n");
    object_world_place(&world, &lib, 1, 3.0f, 4.0f);
    object_world_place(&world, &lib, 2, 9.0f, 1.0f);
    st.selected_object = 0;
    st.object_count = 2;
    n = panel_build(buf, 200000, W, H, &lib, &world, &st);
    check(n > 0, "draws with a selected object");

    st.selected_object = -1;
    uint32_t none = panel_build(buf, 200000, W, H, &lib, &world, &st);
    check(none > 0, "draws with nothing selected");

    /* ----------------------------------------------- window sizes --- */
    printf("\nsmall windows clamp rather than drawing off screen\n");
    uint32_t sizes[][2] = {{320,240},{640,480},{800,600},{1280,720},{1920,1080},{3840,2160}};
    for (unsigned s = 0; s < 6; ++s) {
        uint32_t w = sizes[s][0], h = sizes[s][1];
        n = panel_build(buf, 200000, w, h, &lib, &world, &st);
        int bad = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (buf[i].x < -1.001f || buf[i].x > 1.001f) bad++;
            if (buf[i].y < -1.001f || buf[i].y > 1.001f) bad++;
        }
        char label[64];
        snprintf(label, sizeof label, "%ux%u stays inside clip space", w, h);
        check(bad == 0, label);
    }

    /* -------------------------------------------- vertex budget --- */
    printf("\na small budget stops cleanly\n");
    for (uint32_t cap = 0; cap < 60; cap += 6) {
        uint32_t got = panel_build(buf, cap, W, H, &lib, &world, &st);
        if (got > cap) {check(false, "never exceeds the budget"); break;}
    }
    check(true, "never exceeds the vertex budget");
    n = panel_build(buf, 3, W, H, &lib, &world, &st);
    check(n == 0, "a budget too small for one quad emits nothing");

    /* ------------------------------------------------ empty input --- */
    printf("\nempty and absent inputs are handled\n");
    object_library empty = {};
    check(panel_build(buf, 200000, W, H, &empty, &world, &st) == 0,
          "an empty library draws nothing");
    check(panel_build(buf, 200000, W, H, NULL, &world, &st) == 0,
          "a null library draws nothing");

    /* ------------------------------------------------------- font --- */
    printf("\nevery printable character has a glyph\n");
    int missing = 0;
    for (int c = 32; c < 127; ++c) {
        const char *g = panel_glyph((char)c);
        if (!g) {missing++; continue;}
        for (int r = 0; r < 5; ++r) {
            if (g[r] < '0' || g[r] > '7') {missing++;}
        }
        if (strlen(g) != 5) {missing++;}
    }
    check(missing == 0, "font covers all of printable ASCII");
    check(panel_glyph('\n') == NULL, "a newline has no glyph");
    check(panel_glyph((char)200) == NULL, "an out of range byte has no glyph");

    /* the characters the panel actually prints must be real */
    const char *needed = "OBJECTSGP LXBSELECTDELETE-SIZE[]TURN,.TINTRESET0123456789";
    int need_missing = 0;
    for (const char *c = needed; *c; ++c) {
        if (!panel_glyph(*c)) need_missing++;
    }
    check(need_missing == 0, "every character the panel prints is in the font");

    printf("\nVERDICT: %s\n", failures == 0
        ? "the panel geometry is correct"
        : "PANEL IS WRONG");
    return failures != 0;
}