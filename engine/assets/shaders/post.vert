#version 450

// Fullscreen triangle for post-processing passes: three vertices generated
// from gl_VertexIndex, no vertex buffers, no push constants. The oversized
// triangle covers the whole target with a single draw.

layout(location = 0) out vec2 vUv;

void main() {
    vec2 positions[3] = vec2[3](
        vec2(-1.0, -1.0),
        vec2( 3.0, -1.0),
        vec2(-1.0,  3.0)
    );
    vec2 pos = positions[gl_VertexIndex];
    gl_Position = vec4(pos, 0.0, 1.0);

    // Map NDC to texture coordinates. Vulkan's NDC y points down: (-1,-1) is
    // the top-left of the target, and texture v=0 is texel row 0 — the row an
    // earlier pass wrote at the top of its target. Sampling with uv as-is
    // therefore preserves orientation (no projection matrix with a y-flip is
    // in play; adding "uv.y = 1 - uv.y" here would display the scene upside
    // down).
    vUv = pos * 0.5 + 0.5;
}
