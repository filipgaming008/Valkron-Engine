#version 450

// Mesh vertex shader: static meshes (position/normal/uv) drawn with a
// per-object model matrix push constant and the scene camera's view/projection
// from the UBO at set 0. Material state (albedo texture, tint, shininess)
// lives in the descriptor set at set 1, bound per object by drawMesh — the
// fragment stage consumes it there. Lighting runs in view space, so the
// needed vectors are transformed here.

layout(set = 0, binding = 0) uniform CameraUbo {
    mat4 view;
    mat4 proj;
} camera;

layout(push_constant) uniform Push {
    mat4 model;
} pc;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;

layout(location = 0) out vec3 vNormal;    // view space
layout(location = 1) out vec3 vViewPos;   // view space
layout(location = 2) out vec2 vUv;
layout(location = 3) out vec3 vLightDir;  // view space

// Fixed world-space directional light: the direction TOWARD the light
// source (the sun sits up and to the right), normalized in the fragment
// stage. diffuse = max(dot(N, L), 0) then lights faces facing the light.
const vec3 worldLightDir = vec3(0.5, 1.0, 0.35);

void main() {
    vec4 world = pc.model * vec4(inPosition, 1.0);
    vViewPos = (camera.view * world).xyz;
    // The rotation part of the model matrix: exact for uniform scales (what
    // the demo primitives use; skew from non-uniform scaling is accepted).
    vNormal = mat3(camera.view) * (mat3(pc.model) * inNormal);
    vLightDir = mat3(camera.view) * worldLightDir;
    vUv = inUv;
    gl_Position = camera.proj * camera.view * world;
}
