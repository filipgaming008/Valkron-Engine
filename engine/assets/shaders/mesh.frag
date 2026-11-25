#version 450

// Lit mesh fragment: Blinn-Phong with the per-object tint as albedo. All
// vectors arrive in view space (see mesh.vert), so the view direction is
// simply -position; the light direction was transformed per-vertex and is
// constant across each triangle.

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vViewPos;
layout(location = 2) in vec2 vUv;
layout(location = 3) in vec4 vTint;
layout(location = 4) in vec3 vLightDir;

layout(location = 0) out vec4 outColor;

const vec3 lightColor = vec3(1.0, 0.98, 0.92);
const float ambient = 0.25;
const float specularStrength = 0.4;
const float shininess = 48.0;

void main() {
    vec3 normal = normalize(vNormal);
    vec3 lightDir = normalize(vLightDir);
    vec3 viewDir = normalize(-vViewPos);

    float diffuse = max(dot(normal, lightDir), 0.0);
    vec3 halfDir = normalize(lightDir + viewDir);
    float specular = pow(max(dot(normal, halfDir), 0.0), shininess) * specularStrength;

    vec3 color = vTint.rgb * (ambient + diffuse * lightColor) + specular * lightColor;
    outColor = vec4(color, vTint.a);
}
