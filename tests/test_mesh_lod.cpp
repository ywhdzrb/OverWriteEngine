// 自动 LOD 生成测试：程序化地形网格 → 多级减面，验证比例、索引合法性、
// 包围盒与 UV 保持。纯 CPU 测试，不创建窗口。

#include <ow/gfx/mesh_lod.hpp>

#include <glm/glm.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

// 生成起伏地形网格：位置/法线/UV，顶点按网格重复以模拟真实导入数据的接缝。
ow::gfx::MeshData makeTerrain(int resolution) {
    ow::gfx::MeshData mesh;
    const int count = resolution + 1;
    mesh.vertices_.reserve(static_cast<std::size_t>(count * count));
    for (int z = 0; z <= resolution; ++z) {
        for (int x = 0; x <= resolution; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(resolution);
            const float v = static_cast<float>(z) / static_cast<float>(resolution);
            const float world_x = u * 2.0f - 1.0f;
            const float world_z = v * 2.0f - 1.0f;
            const float height = 0.18f * std::sin(world_x * 5.0f) * std::cos(world_z * 4.0f);
            ow::gfx::Vertex vertex;
            vertex.position_ = {world_x, height, world_z};
            // 解析偏导得到法线，避免用常量上方向掩盖简化的几何误差
            const float dx = 0.18f * 5.0f * std::cos(world_x * 5.0f) * std::cos(world_z * 4.0f);
            const float dz = -0.18f * 4.0f * std::sin(world_x * 5.0f) * std::sin(world_z * 4.0f);
            vertex.normal_ = glm::normalize(glm::vec3(-dx, 1.0f, -dz));
            vertex.uv_ = {u, v};
            vertex.color_ = {1.0f, 1.0f, 1.0f};
            mesh.vertices_.push_back(vertex);
        }
    }
    for (int z = 0; z < resolution; ++z) {
        for (int x = 0; x < resolution; ++x) {
            const std::uint32_t i0 = static_cast<std::uint32_t>(z * count + x);
            const std::uint32_t i1 = i0 + 1;
            const std::uint32_t i2 = i0 + static_cast<std::uint32_t>(count);
            const std::uint32_t i3 = i2 + 1;
            mesh.indices_.insert(mesh.indices_.end(), {i0, i2, i1, i1, i2, i3});
        }
    }
    return mesh;
}

// 树 + 叶片卡片：一个树干 island + 若干独立 quad island
ow::gfx::MeshData makeFoliage() {
    ow::gfx::MeshData mesh;
    const auto add_quad = [&](glm::vec3 center, float size) {
        const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices_.size());
        const glm::vec3 half{size * 0.5f, size * 0.5f, 0.0f};
        const glm::vec3 positions[4] = {center - half, center + glm::vec3(half.x, -half.y, 0.0f),
                                        center + half, center + glm::vec3(-half.x, half.y, 0.0f)};
        for (const glm::vec3& position : positions) {
            ow::gfx::Vertex vertex;
            vertex.position_ = position;
            vertex.normal_ = {0.0f, 0.0f, 1.0f};
            vertex.uv_ = {position.x, position.y};
            mesh.vertices_.push_back(vertex);
        }
        mesh.indices_.insert(mesh.indices_.end(),
                             {base, base + 1, base + 2, base, base + 2, base + 3});
    };

    // 树干：0..4 高的立方体（12 三角形，面积远大于叶片）
    const std::uint32_t base = 0;
    const glm::vec3 corners[8] = {{-0.5f, 0.0f, -0.5f}, {0.5f, 0.0f, -0.5f},
                                  {0.5f, 4.0f, -0.5f},  {-0.5f, 4.0f, -0.5f},
                                  {-0.5f, 0.0f, 0.5f},  {0.5f, 0.0f, 0.5f},
                                  {0.5f, 4.0f, 0.5f},   {-0.5f, 4.0f, 0.5f}};
    for (const glm::vec3& corner : corners) {
        ow::gfx::Vertex vertex;
        vertex.position_ = corner;
        vertex.normal_ = glm::normalize(corner);
        mesh.vertices_.push_back(vertex);
    }
    const std::uint32_t trunk_indices[] = {
        base + 0, base + 1, base + 2, base + 0, base + 2, base + 3,
        base + 4, base + 6, base + 5, base + 4, base + 7, base + 6,
        base + 0, base + 4, base + 5, base + 0, base + 5, base + 1,
        base + 3, base + 2, base + 6, base + 3, base + 6, base + 7,
        base + 0, base + 3, base + 7, base + 0, base + 7, base + 4,
        base + 1, base + 5, base + 6, base + 1, base + 6, base + 2,
    };
    mesh.indices_.insert(mesh.indices_.end(), std::begin(trunk_indices),
                         std::end(trunk_indices));

    for (int i = 0; i < 60; ++i) {
        const float angle = static_cast<float>(i) * 2.399963f;
        const float radius = 1.0f + 0.8f * (static_cast<float>(i % 5) / 4.0f);
        const float height = 1.5f + 3.0f * (static_cast<float>((i * 7) % 60) / 60.0f);
        add_quad({std::cos(angle) * radius, height, std::sin(angle) * radius}, 0.5f);
    }
    return mesh;
}

} // namespace

int main() {
    const ow::gfx::MeshData source = makeTerrain(48);
    const std::size_t source_triangles = source.indices_.size() / 3;
    check(source_triangles == 48 * 48 * 2, "源网格三角形数量错误");

    ow::gfx::MeshLodOptions options;
    options.ratios_ = {0.5f, 0.25f, 0.125f};
    options.target_error_ = 0.02f;
    options.min_triangles_ = 32;
    const ow::gfx::MeshLodChain chain = ow::gfx::generateMeshLods(source, options);

    check(!chain.levels_.empty(), "应生成至少一级 LOD");
    check(chain.source_triangles_ == source_triangles, "源三角形统计错误");
    check(source.indices_.size() == source_triangles * 3, "源网格被修改");

    std::size_t previous_triangles = source_triangles;
    for (std::size_t level_index = 0; level_index < chain.levels_.size(); ++level_index) {
        const ow::gfx::MeshLodLevel& level = chain.levels_[level_index];
        const std::size_t triangles = level.geometry_.indices_.size() / 3;
        check(triangles > 0 && triangles < previous_triangles,
              "LOD 三角形数必须严格递减");
        check(level.geometry_.vertices_.size() > 0, "LOD 顶点不能为空");
        check(level.ratio_ > 0.0f && level.ratio_ < 1.0f, "LOD 实际比例越界");
        check(std::isfinite(level.error_) && level.error_ >= 0.0f, "LOD 误差非法");
        previous_triangles = triangles;

        for (const std::uint32_t index : level.geometry_.indices_) {
            check(index < level.geometry_.vertices_.size(), "LOD 索引越界");
        }
        for (const ow::gfx::Vertex& vertex : level.geometry_.vertices_) {
            check(std::isfinite(vertex.position_.x) && std::isfinite(vertex.position_.y) &&
                      std::isfinite(vertex.position_.z),
                  "LOD 顶点坐标出现 NaN/Inf");
            check(vertex.position_.x >= -1.05f && vertex.position_.x <= 1.05f &&
                      vertex.position_.z >= -1.05f && vertex.position_.z <= 1.05f,
                  "LOD 顶点超出源网格水平范围");
            check(std::abs(vertex.position_.y) <= 0.25f, "LOD 顶点高度偏离过大");
            check(vertex.uv_.x >= -0.01f && vertex.uv_.x <= 1.01f &&
                      vertex.uv_.y >= -0.01f && vertex.uv_.y <= 1.01f,
                  "LOD UV 超出原范围");
        }
    }
    check(chain.levels_.size() == 3, "三级 LOD 应全部生成");
    if (!chain.levels_.empty()) {
        check(chain.levels_.back().ratio_ < 0.3f, "最远 LOD 减面不足");
    }

    // 退化输入：空网格/非三角形索引，返回空链而不是崩溃
    ow::gfx::MeshData empty;
    check(ow::gfx::generateMeshLods(empty).levels_.empty(), "空网格应返回空链");
    ow::gfx::MeshData invalid = source;
    invalid.indices_.pop_back();
    check(ow::gfx::generateMeshLods(invalid).levels_.empty(), "非三角形索引应返回空链");

    // alpha 卡片：同一网格，卡片模式应丢弃更多独立叶片 island
    {
        const ow::gfx::MeshData foliage = makeFoliage();
        ow::gfx::MeshLodOptions card_options;
        card_options.ratios_ = {0.5f};
        card_options.target_error_ = 0.03f;
        card_options.min_triangles_ = 8;
        card_options.lock_border_ = true;  // 边界锁定会阻止 QEM 收缩叶片
        const std::size_t source_foliage_triangles = foliage.indices_.size() / 3;
        const ow::gfx::MeshLodChain normal =
            ow::gfx::generateMeshLods(foliage, card_options);
        card_options.alpha_card_mode_ = true;
        const ow::gfx::MeshLodChain cards =
            ow::gfx::generateMeshLods(foliage, card_options);
        check(!cards.levels_.empty(), "alpha 卡片 LOD 应生成");
        if (!cards.levels_.empty()) {
            const std::size_t card_triangles =
                cards.levels_[0].geometry_.indices_.size() / 3;
            check(card_triangles < source_foliage_triangles * 0.85f,
                  "alpha 卡片模式应显著减少叶片三角形");
            if (!normal.levels_.empty()) {
                check(card_triangles <= normal.levels_[0].geometry_.indices_.size() / 3,
                      "alpha 卡片模式三角形应不多于普通减面");
            }
            std::printf("[OK] mesh_lod alpha 卡片：%zu → %zu 三角形\n",
                        source_foliage_triangles, card_triangles);
        }
    }

    if (g_failures == 0) {
        std::printf("[OK] mesh_lod：%zu 三角形 → ", source_triangles);
        for (std::size_t i = 0; i < chain.levels_.size(); ++i) {
            std::printf("%zu%s", chain.levels_[i].geometry_.indices_.size() / 3,
                        i + 1 < chain.levels_.size() ? " → " : "");
        }
        std::printf("（误差 %.4f）\n", chain.levels_.empty() ? 0.0f : chain.levels_.back().error_);
    }
    return g_failures == 0 ? 0 : 1;
}
