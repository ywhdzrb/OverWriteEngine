#version 450

// 天空：直接按视线方向采样 equirect HDR 环境贴图，背景与 IBL 氛围一致。
// 太阳光晕已经包含在 HDR 中，不再叠加程序化光晕，避免双重高光。

layout(location = 0) in vec2 in_uv;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
} frame;

layout(set = 4, binding = 0) uniform sampler2D environment_texture;

layout(location = 0) out vec4 out_color;

vec2 directionToEquirectUV(vec3 direction) {
    return vec2(atan(direction.z, direction.x) * 0.15915494309 + 0.5,
                acos(clamp(direction.y, -1.0, 1.0)) * 0.31830988618);
}

void main() {
    vec2 ndc = in_uv * 2.0 - 1.0;
    vec4 far_point = inverse(frame.view_projection) * vec4(ndc, 1.0, 1.0);
    vec3 direction = normalize(far_point.xyz / far_point.w - frame.camera_position.xyz);

    vec3 sky = textureLod(environment_texture, directionToEquirectUV(direction), 0.0).rgb;
    out_color = vec4(sky, 1.0);
}
