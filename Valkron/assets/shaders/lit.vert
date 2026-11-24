#version 460 core

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec4 aColor;

layout(std140, binding = 0) uniform CameraBlock {
    mat4 view;
    mat4 projection;
    vec3 position;
    float _pad;
} camera;

uniform mat4 u_model;

out vec3 v_WorldPos;
out vec3 v_WorldNormal;
out vec2 v_UV;

void main() {
    vec4 worldPos = u_model * vec4(aPos, 1.0);
    v_WorldPos = worldPos.xyz;
    v_WorldNormal = mat3(u_model) * aNormal;
    v_UV = aUV;

    gl_Position = camera.projection * camera.view * worldPos;
}
