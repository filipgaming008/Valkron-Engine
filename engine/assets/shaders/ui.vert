#version 450

// UI vertex stage (milestone D): axis-aligned quads in top-left pixel space.
//
// The push constant carries a fresh orthographic projection every frame,
// built so UI coordinates map 1:1 onto framebuffer pixels: glm::ortho(0, w,
// 0, h, 0, 1) sends the BOTTOM edge (y=0) to NDC -1, which is the top of a
// Vulkan viewport, so y grows downward exactly like the UI space does. Vertex
// z stays 0, which the near=0/far=1 mapping keeps inside the clip range (the
// UI pipeline runs with depth test/write off).
//
// Vertex layout (UIVertex, 32 bytes, interleaved):
//   location 0: pos   (vec2)   - pixel space, top-left origin
//   location 1: uv    (vec2)   - white texel for solid quads, pixel-within-
//                                rect for SDF quads, atlas box for glyphs
//   location 2: color (vec4)   - straight (non-premultiplied) RGBA
//
// The fragment stage reads the SDF shape + texture-mode state from the same
// push constant block (identical layout in both stages), pushed per draw run
// by UIRenderer::record — the SDF params live outside the 32-byte vertex
// (uniform state, one push per run).

layout(push_constant) uniform Push {
    mat4 ortho;        // vertex: the frame's ortho projection
    vec4 shape;        // fragment: SDF (width, height, cornerRadius, borderWidth) px
    vec4 borderColor;  // fragment: SDF ring color (rgba)
    vec4 flags;        // fragment: x texture mode, y sdf mask mode
} pc;

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aColor;

layout(location = 0) out vec2 vUv;
layout(location = 1) out vec4 vColor;

void main() {
    gl_Position = pc.ortho * vec4(aPos, 0.0, 1.0);
    vUv = aUv;
    vColor = aColor;
}
