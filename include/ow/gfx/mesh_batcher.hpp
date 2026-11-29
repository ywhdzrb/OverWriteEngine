// 静态网格批处理：把多个 (MeshData, 变换) 合并成一个大网格（CPU 烘焙）。
// 用途：植被/岩石/重复道具等静态实例，把 N 个 draw call 合并为 1 个。
// 约束：只适合静态物体（变换在合并时固定）；动态/蒙皮网格不要合并。

#pragma once

#include <cstddef>

#include <glm/glm.hpp>

#include "ow/gfx/mesh_loader.hpp"

namespace ow::gfx {

class MeshBatcher {
public:
    // 追加一个实例（变换在合并时烘焙到顶点，法线用逆转置变换）
    void add(const MeshData& mesh, const glm::mat4& transform);
    // 取出合并结果（调用后内部缓冲清空）
    [[nodiscard]] MeshData take();
    void clear();
    [[nodiscard]] std::size_t instanceCount() const noexcept {
        return instance_count_;
    }
    [[nodiscard]] bool empty() const noexcept {
        return instance_count_ == 0;
    }

private:
    MeshData merged_;
    std::size_t instance_count_ = 0;
};

} // namespace ow::gfx
