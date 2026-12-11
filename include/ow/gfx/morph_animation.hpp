// glTF 形态键权重动画：解析 animation channel 的 target path = weights。

#pragma once

#include <ow/anim/morph_clip.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ow::gfx {

struct MorphClipBinding {
    std::string name_;
    std::string node_name_;
    std::uint32_t node_index_ = 0;
    std::uint32_t target_count_ = 0;
    anim::MorphClip clip_;
};

// 解析 .gltf/.glb 中所有 weights 动画；每个 channel 一项。
// 需要外部 .bin 相对文件目录可访问（与模型加载一致）。
[[nodiscard]] std::vector<MorphClipBinding> loadGltfMorphClips(std::string_view path);

} // namespace ow::gfx
