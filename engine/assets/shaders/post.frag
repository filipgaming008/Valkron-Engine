#version 450

// Post-process the scene: sample the offscreen color target, apply a vignette
// (darken towards the edges) and a subtle warm tint.

layout(binding = 0) uniform sampler2D uScene;

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

void main() {
    vec3 color = texture(uScene, vUv).rgb;

    // Vignette: k scales how quickly the edges fall off.
    const float k = 1.0;
    vec2 centered = vUv - 0.5;
    color *= 1.0 - dot(centered, centered) * k;

    // Subtle warm tint.
    color *= vec3(1.05, 1.0, 0.92);

    outColor = vec4(color, 1.0);
}
