#version 450

/* The scene is built in world space on the CPU and the per frame
   view-projection matrix arrives as a push constant, so the vertex stage only
   has to do the one transform.

   The sky is a separate draw of the first three vertices in the buffer, whose
   positions are already in clip space. pc.sky.y selects which path runs.
   A flag in the colour would not do: lit faces have colour.r above 0.5. */

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_color;

layout(push_constant) uniform push_block {
    mat4 view_proj;     /* offset  0, 64 bytes */
    vec4 sky;           /* offset 64: x = horizon row in pixels, y = mode,
                                  z = ghost alpha */
    vec4 sky_top;       /* offset 80 */
    vec4 sky_horizon;   /* offset 96 */
} pc;

layout(location = 0) out vec3  frag_color;
layout(location = 1) out float frag_is_sky;

void main() {
    if (pc.sky.y < 0.5) {
        frag_color = vec3(0.0);
        frag_is_sky = 1.0;
        gl_Position = vec4(in_position.xyz, 1.0);   /* already clip space */
        return;
    }

    frag_color = in_color;
    frag_is_sky = 0.0;

    if (pc.sky.y > 1.5 && pc.sky.y < 2.5) {
        /* the HUD is already in clip space and must not be projected again */
        gl_Position = vec4(in_position.xyz, 1.0);
        return;
    }

    /* modes 1 (scene) and 3 (ghost) are both real world geometry and are
       projected the same way; the fragment stage decides the alpha */
    gl_Position = pc.view_proj * vec4(in_position, 1.0);
}
