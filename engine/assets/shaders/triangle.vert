#version 450

layout(push_constant) uniform Push {
    vec4 positions[3];
    vec4 color;
} pc;

layout(location = 0) out vec3 vColor;

void main() {
    gl_Position = pc.positions[gl_VertexIndex];
    vColor = pc.color.rgb;
}
