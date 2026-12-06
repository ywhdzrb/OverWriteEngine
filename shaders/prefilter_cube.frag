#version 450

// cube 探针 GGX 预过滤：渲染目标为 cube 的某一面/mip，源为已捕获的 cube base。
// push: x = roughness, y = face index (0..5)；uv 来自 fullscreen.vert。

layout(location = 0) in vec2 in_uv;

layout(set = 1, binding = 0) uniform samplerCube source_cube;

layout(push_constant) uniform PrefilterPush {
    float roughness;
    uint face;
    vec2 padding;
} pc;

layout(location = 0) out vec4 out_color;

const float PI = 3.14159265359;

vec3 faceDirection(uint face, vec2 uv) {
    vec3 forward;
    vec3 up;
    if (face == 0) {
        forward = vec3(1.0, 0.0, 0.0); up = vec3(0.0, 1.0, 0.0);
    } else if (face == 1) {
        forward = vec3(-1.0, 0.0, 0.0); up = vec3(0.0, 1.0, 0.0);
    } else if (face == 2) {
        forward = vec3(0.0, 1.0, 0.0); up = vec3(0.0, 0.0, 1.0);
    } else if (face == 3) {
        forward = vec3(0.0, -1.0, 0.0); up = vec3(0.0, 0.0, -1.0);
    } else if (face == 4) {
        forward = vec3(0.0, 0.0, 1.0); up = vec3(0.0, 1.0, 0.0);
    } else {
        forward = vec3(0.0, 0.0, -1.0); up = vec3(0.0, 1.0, 0.0);
    }
    const vec3 right = normalize(cross(up, forward));
    return normalize(forward + right * (uv.x * 2.0 - 1.0) + up * (1.0 - uv.y * 2.0));
}

float radicalInverse(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

vec2 hammersley(uint index, uint count) {
    return vec2(float(index) / float(count), radicalInverse(index));
}

vec3 importanceSampleGgx(vec2 xi, vec3 normal, float roughness) {
    const float a = roughness * roughness;
    const float phi = 2.0 * PI * xi.x;
    const float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
    const float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    const vec3 halfVector = vec3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);
    const vec3 up = abs(normal.y) < 0.999 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    const vec3 tangent = normalize(cross(up, normal));
    const vec3 bitangent = cross(normal, tangent);
    return normalize(tangent * halfVector.x + bitangent * halfVector.y +
                     normal * halfVector.z);
}

void main() {
    const vec3 normal = faceDirection(pc.face, in_uv);
    if (pc.roughness < 0.001) {
        out_color = vec4(textureLod(source_cube, normal, 0.0).rgb, 1.0);
        return;
    }
    const vec3 view = normal;
    vec3 sum = vec3(0.0);
    float weight = 0.0;
    for (uint i = 0u; i < 64u; ++i) {
        const vec3 halfVector =
            importanceSampleGgx(hammersley(i, 64u), normal, pc.roughness);
        const vec3 light = normalize(2.0 * dot(view, halfVector) * halfVector - view);
        const float ndotl = max(dot(normal, light), 0.0);
        if (ndotl > 0.0) {
            sum += textureLod(source_cube, light, 0.0).rgb * ndotl;
            weight += ndotl;
        }
    }
    out_color = vec4(weight > 0.0 ? sum / weight : textureLod(source_cube, normal, 0.0).rgb,
                     1.0);
}
