// 网格组件：实体渲染一个共享网格资产。
// 所有权：共享指针——网格生命周期独立于实体，同一网格可被任意多个实体复用。

#pragma once

#include <memory>
#include <utility>

#include "ow/scene/scene.hpp"

namespace ow::gfx {

class Mesh;

struct MeshComponent final : scene::Component {
    std::shared_ptr<Mesh> mesh_;

    explicit MeshComponent(std::shared_ptr<Mesh> mesh) : mesh_(std::move(mesh)) {}
};

} // namespace ow::gfx
