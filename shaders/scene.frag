#version 450

/* Colour is computed per face on the CPU, deliberately. The GPU side stays a
   pure transform so that comparing this path against the software renderer
   tests the Vulkan plumbing, not two different shading models.

   The sky is the one exception: it is a gradient anchored to the projected
   horizon, which mirrors what the software renderer computes on the CPU so
   the two images line up. */

layout(location = 0) in vec3  frag_color;
layout(location = 1) in float frag_is_sky;

layout(push_constant) uniform push_block {
    mat4 view_proj;
    vec4 sky;           /* x = horizon row in pixels, y = mode */
    vec4 sky_top;
    vec4 sky_horizon;
} pc;

layout(location = 0) out vec4 out_color;

void main() {
    if (frag_is_sky > 0.5) {
        float horizon = pc.sky.x;
        float t = 0.0;
        if (horizon > 0.0) {
            t = (horizon - gl_FragCoord.y) / horizon;
        } else if (gl_FragCoord.y < horizon) {
            t = 1.0;
        }
        t = clamp(t, 0.0, 1.0);
        out_color = vec4(mix(pc.sky_horizon.rgb, pc.sky_top.rgb, t), 1.0);
        return;
    }

    out_color = vec4(frag_color, 1.0);
}
