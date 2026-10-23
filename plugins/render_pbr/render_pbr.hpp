// PBR（写实渲染）插件：材质预设 + 写实光照基线。
// 引擎 Renderer 负责着色模型管线；本插件提供 metallic/roughness 工作流的材质工厂，
// 以及一套适合 PBR 的太阳/环境参数（示例可直接调用 configure）。

#pragma once

#include <memory>

#include <glm/glm.hpp>

#include "ow/gfx/material.hpp"

namespace ow::gfx {
class Renderer;
class Texture;
} // namespace ow::gfx

namespace render_pbr {

struct Preset {
    glm::vec3 base_color_{1.0f, 1.0f, 1.0f};
    float metallic_ = 0.0f;   // 0 = 电介质，1 = 金属
    float roughness_ = 0.5f;  // 0.04..1
    float ao_ = 1.0f;
    float alpha_ = 1.0f;
    glm::vec2 uv_scale_{1.0f, 1.0f};
};

// 创建 PBR 材质（可选 albedo 贴图）；材质的 shading_ 设为 ShadingModel::Pbr
[[nodiscard]] std::shared_ptr<ow::gfx::Material> makeMaterial(
    const Preset& preset, std::shared_ptr<ow::gfx::Texture> albedo = {});

// 写实风格的光照基线（较高的太阳强度 + 低环境光，突出高光与金属反射）
void configure(ow::gfx::Renderer& renderer);

} // namespace render_pbr
