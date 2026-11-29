// 模型加载自检：OBJ / GLB / FBX 的顶点、索引、法线与节点/轴变换（纯 CPU）。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/gfx/mesh_loader.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool approx(float value, float expected, float tolerance) {
    return std::abs(value - expected) <= tolerance;
}

struct Bounds {
    glm::vec3 min_{std::numeric_limits<float>::max()};
    glm::vec3 max_{std::numeric_limits<float>::lowest()};

    void add(const glm::vec3& point) {
        min_ = glm::min(min_, point);
        max_ = glm::max(max_, point);
    }
    [[nodiscard]] glm::vec3 size() const {
        return max_ - min_;
    }
};

Bounds computeBounds(const ow::gfx::MeshData& mesh) {
    Bounds bounds;
    for (const auto& vertex : mesh.vertices_) {
        bounds.add(vertex.position_);
    }
    return bounds;
}

bool indicesValid(const ow::gfx::MeshData& mesh) {
    if (mesh.indices_.size() % 3 != 0) {
        return false;
    }
    for (const std::uint32_t index : mesh.indices_) {
        if (index >= mesh.vertices_.size()) {
            return false;
        }
    }
    return true;
}

bool normalsUnit(const ow::gfx::MeshData& mesh) {
    for (const auto& vertex : mesh.vertices_) {
        if (std::abs(glm::length(vertex.normal_) - 1.0f) > 0.02f) {
            return false;
        }
    }
    return true;
}

std::string assetPath(const char* relative) {
    return std::string(OW_ASSET_DIR) + "/" + relative;
}

} // namespace

int main() {
    // 1. OBJ（既有格式）
    {
        const ow::gfx::MeshData mesh = ow::gfx::loadMeshData(assetPath("torus.obj"));
        check(!mesh.vertices_.empty() && !mesh.indices_.empty(), "OBJ 顶点/索引非空");
        check(indicesValid(mesh), "OBJ 索引有效且为三角形");
        check(normalsUnit(mesh), "OBJ 法线已归一化");
    }

    // 2. GLB：Blender 导出的 2m 立方体（节点变换为平移）
    {
        const ow::gfx::MeshData mesh = ow::gfx::loadMeshData(assetPath("models/Box.glb"));
        check(!mesh.vertices_.empty() && !mesh.indices_.empty(), "GLB 顶点/索引非空");
        check(indicesValid(mesh), "GLB 索引有效且为三角形");
        check(normalsUnit(mesh), "GLB 法线已归一化");
        const glm::vec3 size = computeBounds(mesh).size();
        check(approx(size.x, 2.0f, 0.05f) && approx(size.y, 2.0f, 0.05f) &&
                  approx(size.z, 2.0f, 0.05f),
              "GLB 尺寸 2m（单位未缩放）");
    }

    // 3. GLB：带旋转/缩放的节点（Monkey）
    {
        const ow::gfx::MeshData mesh = ow::gfx::loadMeshData(assetPath("models/Monkey.glb"));
        check(!mesh.vertices_.empty() && !mesh.indices_.empty(), "GLB Monkey 顶点/索引非空");
        check(indicesValid(mesh), "GLB Monkey 索引有效");
        const glm::vec3 size = computeBounds(mesh).size();
        check(size.x > 0.5f && size.y > 0.5f && size.z > 0.5f, "GLB 节点变换已应用（尺寸非零）");
    }

    // 4. FBX：轴/单位转换后仍为 2m 立方体
    {
        const ow::gfx::MeshData mesh = ow::gfx::loadMeshData(assetPath("models/Box.fbx"));
        check(!mesh.vertices_.empty() && !mesh.indices_.empty(), "FBX 顶点/索引非空");
        check(indicesValid(mesh), "FBX 索引有效且为三角形");
        check(normalsUnit(mesh), "FBX 法线已归一化");
        const glm::vec3 size = computeBounds(mesh).size();
        check(approx(size.x, 2.0f, 0.08f) && approx(size.y, 2.0f, 0.08f) &&
                  approx(size.z, 2.0f, 0.08f),
              "FBX 尺寸 2m（cm→m 与 Z-up→Y-up 转换）");
    }

    // 5. FBX：带节点变换
    {
        const ow::gfx::MeshData mesh = ow::gfx::loadMeshData(assetPath("models/Monkey.fbx"));
        check(!mesh.vertices_.empty() && !mesh.indices_.empty(), "FBX Monkey 顶点/索引非空");
        check(indicesValid(mesh), "FBX Monkey 索引有效");
        const glm::vec3 size = computeBounds(mesh).size();
        check(size.x > 0.5f && size.y > 0.5f && size.z > 0.5f, "FBX 节点变换已应用");
    }

    // 6. loadModelParts：材质拆分、贴图解码、蒙皮
    {
        const auto parts = ow::gfx::loadModelParts(assetPath("models/Box.glb"));
        check(parts.size() == 1, "Box.glb 单子网格");
        check(parts[0].material_.base_color_ != glm::vec4(1.0f), "Box 材质基色已读取");
        check(parts[0].material_.double_sided_, "Box 材质双面（Blender 默认）");
    }
    {
        const auto parts = ow::gfx::loadModelParts(assetPath("models/TexturedBox.glb"));
        check(parts.size() == 1, "TexturedBox 单子网格");
        check(parts[0].material_.albedo_image_ != nullptr, "TexturedBox 贴图已解码");
        if (parts[0].material_.albedo_image_ != nullptr) {
            const auto& image = *parts[0].material_.albedo_image_;
            check(image.width_ == 64 && image.height_ == 64, "贴图尺寸 64x64");
            check(image.pixels_.size() == 64U * 64U * 4U, "贴图像素为 RGBA8");
        }
    }
    {
        const auto parts = ow::gfx::loadModelParts(assetPath("models/SkinnedBox.glb"));
        check(parts.size() == 1, "SkinnedBox 单子网格");
        check(!parts[0].geometry_.vertices_.empty(), "蒙皮模型几何非空");
        check(indicesValid(parts[0].geometry_), "蒙皮模型索引有效");
        const glm::vec3 size = computeBounds(parts[0].geometry_).size();
        check(approx(size.x, 2.0f, 0.2f) && approx(size.y, 2.0f, 0.2f) &&
                  approx(size.z, 2.0f, 0.2f),
              "蒙皮后尺寸保持 2m（绑定姿势）");
    }

    // 7. 不支持格式显式报错
    {
        bool threw = false;
        try {
            (void)ow::gfx::loadMeshData(assetPath("does_not_exist.stl"));
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "未知扩展名抛异常");
    }

    if (g_failures == 0) {
        std::printf("[OK] 模型加载全部通过（OBJ / GLB / FBX）\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
