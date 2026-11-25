#version 450

// Lit mesh fragment: Blinn-Phong sampling the material's albedo texture and
// reading the material's tint + specular exponent from the material
// descriptor (set 1, bound per object by drawMesh). Materials without a
// texture bind a 1x1 white fallback, so tint-only draws keep working. All
// vectors arrive in view space (see mesh.vert), so the view direction is
// simply -position; the light direction was transformed per-vertex and is
// constant across each triangle.

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vViewPos;
layout(location = 2) in vec2 vUv;
layout(location = 3) in vec3 vLightDir;

layout(set = 1, binding = 0) uniform sampler2D uAlbedo;

layout(set = 1, binding = 1) uniform MaterialParams {
    vec4 tint;      // albedo multiplier (rgb) + opacity (a)
    float shininess;
} material;

layout(location = 0) out vec4 outColor;

const vec3 lightColor = vec3(1.0, 0.98, 0.92);
const float ambient = 0.25;
const float specularStrength = 0.4;

void main() {
    vec3 normal = normalize(vNormal);
    vec3 lightDir = normalize(vLightDir);
    vec3 viewDir = normalize(-vViewPos);

    float diffuse = max(dot(normal, lightDir), 0.0);
    vec3 halfDir = normalize(lightDir + viewDir);
    float specular = pow(max(dot(normal, halfDir), 0.0), material.shininess) * specularStrength;

    vec4 albedo = texture(uAlbedo, vUv) * material.tint;
    vec3 color = albedo.rgb * (ambient + diffuse * lightColor) + specular * lightColor;
    outColor = vec4(color, albedo.a);
}
