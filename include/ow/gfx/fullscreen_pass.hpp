// 全屏后处理 pass：无顶点缓冲的全屏三角形 + 单张输入纹理。
// 用于离屏颜色 → 交换链的合成/后处理（灰度、色调映射、FXAA 等）。
// 约束：必须在已开启的 pass 内调用；输入纹理须在 endPass 后（可采样布局）。

#pragma once

#include <memory>
#include <string_view>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class FullscreenPass {
public:
    // shader_dir 下需存在 fullscreen.vert.spv 与 <fragment_name>.frag.spv
    FullscreenPass(rhi::Device& device, std::string_view shader_dir,
                   std::string_view fragment_name);
    ~FullscreenPass();
    FullscreenPass(const FullscreenPass&) = delete;
    FullscreenPass& operator=(const FullscreenPass&) = delete;
    FullscreenPass(FullscreenPass&&) = delete;
    FullscreenPass& operator=(FullscreenPass&&) = delete;

    // 绑定输入纹理并绘制全屏三角形（当前 pass 内）
    void draw(rhi::CommandList& commands, rhi::Texture& source);

private:
    std::unique_ptr<rhi::Pipeline> pipeline_;
};

} // namespace ow::gfx
