// NPR（风格化渲染）插件：Toon 材质预设 + 风格光照基线。
// 引擎 Renderer 负责 Toon 管线（色阶 + 阈值高光 + 边缘光）；
// 本插件提供材质工厂与适合卡通渲染的太阳/环境参数。

#pragma once

#include <memory>

#include <glm/glm.hpp>

#include "ow/gfx/material.hpp"

namespace ow::gfx {
class Renderer;
class Texture;
} // namespace ow::gfx

namespace render_npr {

struct Preset {
    glm::vec3 base_color_{1.0f, 1.0f, 1.0f};
    float toon_steps_ = 3.0f;  // 光照色阶数（2-5 典型）
    float rim_ = 0.8f;         // 边缘光强度
    float specular_ = 0.5f;    // 阈值高光强度
    float alpha_ = 1.0f;
    glm::vec2 uv_scale_{1.0f, 1.0f};
};

// 创建 Toon 材质（可选 albedo 贴图）；shading_ 设为 ShadingModel::Toon
[[nodiscard]] std::shared_ptr<ow::gfx::Material> makeMaterial(
    const Preset& preset, std::shared_ptr<ow::gfx::Texture> albedo = {});

// 风格化光照基线（略低太阳强度，避免色阶过曝；环境光稍高保持暗部可读）
void configure(ow::gfx::Renderer& renderer);

} // namespace render_npr
