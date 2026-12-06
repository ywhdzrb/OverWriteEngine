// 环境贴图（IBL）：HDRI 等距柱状投影 → 浮点纹理 + CPU 漫反射 irradiance。
// 用途：PBR 环境反射与漫反射环境光；无 HDR 时提供程序化天空/地面。
// 约束：纹理由 rhi::Device 创建，Environment 必须在该 Device 之前销毁。

#pragma once

#include <memory>
#include <string_view>
#include <utility>

#include <glm/glm.hpp>

#include "ow/gfx/texture.hpp"

namespace ow::gfx {

class Environment {
public:
    Environment(std::shared_ptr<Texture> radiance, std::shared_ptr<Texture> irradiance,
                std::shared_ptr<Texture> prefiltered = nullptr,
                glm::vec3 sun_direction = glm::vec3(0.0f, 1.0f, 0.0f),
                glm::vec3 sun_color = glm::vec3(1.0f), float sun_intensity = 0.0f,
                float average_luminance = 0.18f)
        : radiance_(std::move(radiance)), irradiance_(std::move(irradiance)),
          prefiltered_(std::move(prefiltered)), sun_direction_(sun_direction),
          sun_color_(sun_color), sun_intensity_(sun_intensity),
          average_luminance_(average_luminance) {}

    // 从 .hdr（stb_image float）加载；失败抛 std::runtime_error
    [[nodiscard]] static std::shared_ptr<Environment> load(rhi::Device& device,
                                                           std::string_view hdr_path);
    // 程序化天空/地面（无需资产）
    [[nodiscard]] static std::shared_ptr<Environment> createDefault(rhi::Device& device);

    [[nodiscard]] const std::shared_ptr<Texture>& radiance() const noexcept {
        return radiance_;
    }
    [[nodiscard]] const std::shared_ptr<Texture>& irradiance() const noexcept {
        return irradiance_;
    }
    // GGX 预过滤的粗糙度反射图集（6 级，每级 256x128）；可空（旧行为）
    [[nodiscard]] const std::shared_ptr<Texture>& prefiltered() const noexcept {
        return prefiltered_;
    }

    // 从 HDR 亮度分布估计的太阳方向（指向太阳）与归一化颜色/强度。
    // 没有明显高亮时 sun_intensity_ 为 0，调用方可继续手动设置。
    [[nodiscard]] const glm::vec3& sunDirection() const noexcept { return sun_direction_; }
    [[nodiscard]] const glm::vec3& sunColor() const noexcept { return sun_color_; }
    [[nodiscard]] float sunIntensity() const noexcept { return sun_intensity_; }
    // 环境平均亮度（用于曝光）；recommendedExposure = log2(0.18 / average)
    [[nodiscard]] float averageLuminance() const noexcept { return average_luminance_; }
    [[nodiscard]] float recommendedExposure() const noexcept;

private:
    std::shared_ptr<Texture> radiance_;
    std::shared_ptr<Texture> irradiance_;
    std::shared_ptr<Texture> prefiltered_;
    glm::vec3 sun_direction_{0.0f, 1.0f, 0.0f};
    glm::vec3 sun_color_{1.0f};
    float sun_intensity_ = 0.0f;
    float average_luminance_ = 0.18f;
};

} // namespace ow::gfx
