#version 460 core

layout(std140, binding = 0) uniform CameraBlock {
    mat4 view;
    mat4 projection;
    vec3 position;
    float _pad;
} camera;

layout(std140, binding = 1) uniform LightBlock {
    vec4 direction;
    vec4 color;
    vec4 position;
    int type;
    int enabled;
    float _pad0;
    float _pad1;
} light;

uniform vec3 u_albedo;
uniform float u_shininess;
uniform int u_useTexture;
layout(binding = 0) uniform sampler2D u_texture;

in vec3 v_WorldPos;
in vec3 v_WorldNormal;
in vec2 v_UV;

out vec4 FragColor;

void main() {
    vec3 baseColor = u_albedo;
    if (u_useTexture == 1) {
        baseColor *= texture(u_texture, v_UV).rgb;
    }

    if (light.enabled == 0) {
        FragColor = vec4(baseColor * 0.2, 1.0);
        return;
    }

    vec3 normal = normalize(v_WorldNormal);
    vec3 lightDir = normalize(-light.direction.xyz);

    float ambientStrength = 0.15;
    vec3 ambient = ambientStrength * light.color.rgb;

    float diff = max(dot(normal, lightDir), 0.0);
    vec3 diffuse = diff * light.color.rgb * light.color.a;

    vec3 viewDir = normalize(camera.position - v_WorldPos);
    vec3 reflectDir = reflect(-lightDir, normal);
    float spec = pow(max(dot(viewDir, reflectDir), 0.0), u_shininess);
    vec3 specular = spec * light.color.rgb * light.color.a * 0.5;

    vec3 result = baseColor * (ambient + diffuse) + specular;
    FragColor = vec4(result, 1.0);
}
