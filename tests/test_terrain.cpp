// 地形/植被 CPU 测试：高度采样、法线、分块 LOD/裙边、植被撒点的过滤与确定性。
// 不创建窗口。

#include <ow/gfx/terrain.hpp>

#include <cstddef>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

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

std::vector<float> flatHeights(std::uint32_t resolution, float height = 0.0f) {
    return std::vector<float>(static_cast<std::size_t>(resolution) * resolution, height);
}

} // namespace

int main() {
    using ow::gfx::Terrain;
    using ow::gfx::VegetationScatterConfig;

    // 平地：采样、法线、分块 LOD 与裙边
    {
        Terrain terrain(17, 16.0f, flatHeights(17));
        check(approx(terrain.heightAt(0.0f, 0.0f), 0.0f, 1e-5f), "平地高度");
        check(approx(terrain.normalAt(3.0f, -2.0f).y, 1.0f, 1e-5f), "平地法线朝上");

        const std::uint32_t steps[] = {1, 2, 4};
        const auto chunks = terrain.buildChunks(2, 8, steps, 1.0f);
        check(chunks.size() == 4, "2x2 分块数量");
        check(chunks[0].lods_.size() == 3, "chunk LOD 数量");
        check(chunks[0].radius_ > 0.0f, "chunk 包围球半径");
        check(approx(chunks[0].origin_.x, -8.0f, 1e-5f) &&
                  approx(chunks[0].origin_.z, -8.0f, 1e-5f),
              "chunk 原点");
        // 每个 LOD 都必须带四条裙边，三角形数逐级减少
        std::size_t previous_triangles = SIZE_MAX;
        bool decreasing = true;
        bool skirt_present = true;
        for (const auto& lod : chunks[0].lods_) {
            const std::size_t triangles = lod.indices_.size() / 3U;
            decreasing = decreasing && triangles < previous_triangles;
            previous_triangles = triangles;
            bool has_skirt = false;
            for (const auto& vertex : lod.vertices_) {
                has_skirt = has_skirt || vertex.normal_.y < -0.9f;
            }
            skirt_present = skirt_present && has_skirt;
        }
        check(decreasing, "LOD 三角形数递减");
        check(skirt_present, "LOD 网格包含裙边");
        check(chunks[0].lods_[0].vertices_.size() == 117U, "LOD0 顶点数含裙边");

        // 裙边三角形的面法线必须朝 chunk 外侧（否则单面材质会漏缝）
        bool edges_outward = true;
        const auto& lod = chunks[0].lods_[0];
        constexpr float kChunk = 8.0f;
        for (std::size_t i = 0; i + 2 < lod.indices_.size(); i += 3U) {
            const ow::gfx::Vertex& a = lod.vertices_[lod.indices_[i]];
            const ow::gfx::Vertex& b = lod.vertices_[lod.indices_[i + 1U]];
            const ow::gfx::Vertex& c = lod.vertices_[lod.indices_[i + 2U]];
            if (a.normal_.y > -0.9f && b.normal_.y > -0.9f && c.normal_.y > -0.9f) {
                continue;
            }
            const glm::vec3 normal = glm::normalize(glm::cross(b.position_ - a.position_,
                                                               c.position_ - a.position_));
            glm::vec3 outward(0.0f);
            if (a.position_.x < 1e-3f && b.position_.x < 1e-3f && c.position_.x < 1e-3f) {
                outward = {-1.0f, 0.0f, 0.0f};
            } else if (a.position_.x > kChunk - 1e-3f && b.position_.x > kChunk - 1e-3f &&
                       c.position_.x > kChunk - 1e-3f) {
                outward = {1.0f, 0.0f, 0.0f};
            } else if (a.position_.z < 1e-3f && b.position_.z < 1e-3f &&
                       c.position_.z < 1e-3f) {
                outward = {0.0f, 0.0f, -1.0f};
            } else if (a.position_.z > kChunk - 1e-3f && b.position_.z > kChunk - 1e-3f &&
                       c.position_.z > kChunk - 1e-3f) {
                outward = {0.0f, 0.0f, 1.0f};
            } else {
                continue;
            }
            if (glm::dot(normal, outward) < 0.0f) {
                edges_outward = false;
            }
        }
        check(edges_outward, "四边裙边三角形朝外");
    }

    // 斜坡高度场：高度随 X 增长，法线向 -X 倾斜
    {
        constexpr std::uint32_t resolution = 17;
        std::vector<float> heights(static_cast<std::size_t>(resolution) * resolution);
        for (std::uint32_t z = 0; z < resolution; ++z) {
            for (std::uint32_t x = 0; x < resolution; ++x) {
                heights[static_cast<std::size_t>(z) * resolution + x] =
                    static_cast<float>(x) * 0.2f;
            }
        }
        Terrain terrain(resolution, 16.0f, heights);
        check(approx(terrain.heightAt(0.0f, 0.0f), 1.6f, 0.1f), "斜坡中心高度");
        const glm::vec3 normal = terrain.normalAt(0.0f, 0.0f);
        check(normal.x < -0.05f, "斜坡法线向 -X");
    }

    // 植被：平地铺满、同种子一致、不同种子不同、陡坡拒绝
    {
        Terrain flat(33, 20.0f, flatHeights(33));
        VegetationScatterConfig config;
        config.count_ = 100;
        config.min_normal_y_ = 0.9f;
        config.min_scale_ = 0.8f;
        config.max_scale_ = 1.2f;
        config.seed_ = 1234u;
        const auto first = ow::gfx::scatterVegetation(flat, config);
        const auto second = ow::gfx::scatterVegetation(flat, config);
        check(first.size() == 100, "平地植被数量");
        bool all_on_ground = true;
        for (const auto& placement : first) {
            all_on_ground = all_on_ground &&
                            approx(placement.position_.y, 0.0f, 1e-4f) &&
                            std::abs(placement.position_.x) <= 10.0f &&
                            std::abs(placement.position_.z) <= 10.0f;
        }
        check(all_on_ground, "植被落在地形表面范围内");
        bool deterministic = first.size() == second.size();
        if (deterministic) {
            for (std::size_t i = 0; i < first.size(); ++i) {
                deterministic = deterministic &&
                                glm::length(first[i].position_ - second[i].position_) < 1e-6f &&
                                approx(first[i].yaw_, second[i].yaw_, 1e-6f);
            }
        }
        check(deterministic, "相同种子植被结果一致");

        config.seed_ = 999u;
        const auto different = ow::gfx::scatterVegetation(flat, config);
        bool differs = different.size() == first.size();
        if (differs) {
            differs = glm::length(different.front().position_ - first.front().position_) > 1e-5f;
        }
        check(differs, "不同种子植被结果不同");

        // 很陡的 X 斜坡：高度每格 +5m，法线 Y 远小于阈值
        std::vector<float> steep(static_cast<std::size_t>(33) * 33);
        for (std::uint32_t z = 0; z < 33; ++z) {
            for (std::uint32_t x = 0; x < 33; ++x) {
                steep[static_cast<std::size_t>(z) * 33 + x] = static_cast<float>(x) * 5.0f;
            }
        }
        Terrain steep_terrain(33, 20.0f, std::move(steep));
        config.count_ = 100;
        config.min_normal_y_ = 0.9f;
        const auto rejected = ow::gfx::scatterVegetation(steep_terrain, config);
        check(rejected.empty(), "陡坡拒绝全部植被");
    }

    if (g_failures == 0) {
        std::printf("[OK] 地形/植被：高度/法线/LOD/裙边/撒点\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项\n", g_failures);
    return 1;
}
