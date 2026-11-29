// 环境贴图（IBL）：HDRI 等距柱状投影 → 浮点纹理 + CPU 漫反射 irradiance。
// 用途：PBR 环境反射与漫反射环境光；无 HDR 时提供程序化天空/地面。
// 约束：纹理由 rhi::Device 创建，Environment 必须在该 Device 之前销毁。

#pragma once

#include <memory>
#include <string_view>
#include <utility>

#include "ow/gfx/texture.hpp"

namespace ow::gfx {

class Environment {
public:
    Environment(std::shared_ptr<Texture> radiance, std::shared_ptr<Texture> irradiance)
        : radiance_(std::move(radiance)), irradiance_(std::move(irradiance)) {}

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

private:
    std::shared_ptr<Texture> radiance_;
    std::shared_ptr<Texture> irradiance_;
};

} // namespace ow::gfx
