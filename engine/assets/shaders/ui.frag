#version 450

// UI fragment stage (milestone D): multiplies the per-vertex color by the
// red-channel coverage of the bound texture and blends non-premultiplied
// (SrcAlpha / OneMinusSrcAlpha, configured in UIRenderer's pipeline).
//
// Two bindings share this shader through set 0, swapped between the two
// draws of a UI frame:
//   - solid widget quads sample a 1x1 white texture: .r is 1, so the color
//     passes through,
//   - glyph runs sample a font's coverage atlas (R8_UNORM): .r is the glyph
//     coverage that shapes the text out of the per-vertex color.

layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vColor;

layout(set = 0, binding = 0) uniform sampler2D uTexture;

layout(location = 0) out vec4 outColor;

void main() {
    float coverage = texture(uTexture, vUv).r;
    outColor = vec4(vColor.rgb, vColor.a * coverage);
}
