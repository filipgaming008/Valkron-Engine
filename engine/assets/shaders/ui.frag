#version 450

// UI fragment stage (milestone D + UI-3 visual richness). Blends
// non-premultiplied (SrcAlpha / OneMinusSrcAlpha, configured in
// UIRenderer's pipeline). The pushed per-run state selects the path:
//
//   SDF quads (shape.x > 0, UI-3): the uv carries the pixel position within
//   the quad; a rounded-rect signed distance function (corner radius +
//   border ring width from the pushed shape) drives coverage with
//   fwidth-based antialiasing. Filled quads render the ring in the pushed
//   border color and the interior in the vertex color; ring-only quads
//   (border layers under a separate fill quad) render just the band.
//
//   Plain quads sample the bound texture; two modes share the path through
//   set 0, swapped between the draws of a UI frame:
//     - coverage mode (flags.x = 0): solid widget quads sample a 1x1 white
//       texture and glyph runs a font's coverage atlas (R8_UNORM) — .r is
//       the coverage that shapes the per-vertex color out,
//     - RGBA texture mode (flags.x = 1): nine-slice panel cells sample a
//       full-color texture, tinted by the per-vertex color.

layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vColor;

layout(push_constant) uniform Push {
    mat4 ortho;
    vec4 shape;       // (width, height, cornerRadius, borderWidth) px
    vec4 borderColor; // ring color (rgba)
    vec4 flags;       // x: texture mode (0 coverage / 1 rgba), y: sdf mask (0 filled / 1 ring)
} pc;

layout(set = 0, binding = 0) uniform sampler2D uTexture;

layout(location = 0) out vec4 outColor;

/// Signed distance to a rounded box (positive outside). p = position
/// relative to the center, b = half extents, r = corner radius.
float sdRoundBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    if (pc.shape.x > 0.0) {
        const vec2 halfSize = 0.5 * pc.shape.xy;
        const float radius = pc.shape.z;
        const float borderWidth = pc.shape.w;
        const vec2 p = vUv - halfSize;

        const float distOuter = sdRoundBox(p, halfSize, radius);
        // Derivative-based AA: the distance moves ~1 px per fragment, so
        // fwidth scales the smoothstep to the pixel footprint (Vulkan
        // fragment derivatives are core).
        const float aa = max(fwidth(distOuter), 1e-5);
        const float outer = 1.0 - smoothstep(-aa, aa, distOuter);

        float inner = 1.0;
        if (borderWidth > 0.0) {
            const float distInner =
                sdRoundBox(p, max(halfSize - vec2(borderWidth), vec2(0.0)),
                           max(radius - borderWidth, 0.0));
            inner = 1.0 - smoothstep(-aa, aa, distInner);
        }

        if (pc.flags.y > 0.5) {
            // Ring only: the border band between the outer edge and the
            // shrunk inner edge.
            const float ring = outer * (1.0 - inner);
            outColor = vec4(vColor.rgb, vColor.a * ring);
        } else {
            // Filled: the ring (when shaped) in the border color, the
            // interior in the vertex color.
            const vec3 rgb = borderWidth > 0.0
                ? mix(pc.borderColor.rgb, vColor.rgb, inner)
                : vColor.rgb;
            outColor = vec4(rgb, vColor.a * outer);
        }
        return;
    }

    const vec4 tex = texture(uTexture, vUv);
    if (pc.flags.x > 0.5) {
        // Full-color texture (nine-slice cells), tinted.
        outColor = vColor * vec4(tex.rgb, tex.a);
    } else {
        // Coverage (white texture / font atlas): the red channel shapes the
        // per-vertex color's alpha.
        outColor = vec4(vColor.rgb, vColor.a * tex.r);
    }
}
