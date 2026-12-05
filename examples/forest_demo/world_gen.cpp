// 程序化世界几何生成实现。
// 地形用高度场 + 群系顶点色；植被/岩石/草用单位网格实例化后烘焙进静态批次。

#include "world_gen.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "ow/gfx/mesh_batcher.hpp"
#include "terrain.hpp"

namespace forest_demo {
namespace {

constexpr float PI = 3.14159265358979323846f;

std::uint32_t hashCoordinate(int x, int z) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u +
                      static_cast<std::uint32_t>(z) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

float random01(int x, int z) {
    return static_cast<float>(hashCoordinate(x, z) & 0xffffffu) / 16777215.0f;
}

ow::gfx::Vertex makeVertex(const glm::vec3& position, const glm::vec3& normal,
                           const glm::vec2& uv, const glm::vec3& color) {
    ow::gfx::Vertex vertex;
    vertex.position_ = position;
    vertex.normal_ = normal;
    vertex.uv_ = uv;
    vertex.color_ = color;
    return vertex;
}

// 单位圆柱（底面 y=0、顶面 y=1，半径从 r_bottom 收到 r_top），不加端盖
void appendCylinder(ow::gfx::MeshData& data, float r_bottom, float r_top, int sides,
                    const glm::vec3& color) {
    const std::uint32_t base = static_cast<std::uint32_t>(data.vertices_.size());
    for (int i = 0; i <= sides; ++i) {
        const float angle = 2.0f * PI * static_cast<float>(i) / static_cast<float>(sides);
        const glm::vec3 radial{std::cos(angle), 0.0f, std::sin(angle)};
        const glm::vec3 bottom_normal = glm::normalize(radial + glm::vec3(0.0f, 0.0f, 0.0f));
        const glm::vec3 top_normal = glm::normalize(radial);
        data.vertices_.push_back(
            makeVertex(radial * r_bottom, bottom_normal, {static_cast<float>(i) / sides, 1.0f},
                       color * 0.8f));
        data.vertices_.push_back(
            makeVertex(radial * r_top + glm::vec3(0.0f, 1.0f, 0.0f), top_normal,
                       {static_cast<float>(i) / sides, 0.0f}, color));
    }
    for (int i = 0; i < sides; ++i) {
        const std::uint32_t b0 = base + static_cast<std::uint32_t>(i) * 2U;
        const std::uint32_t t0 = b0 + 1U;
        const std::uint32_t b1 = b0 + 2U;
        const std::uint32_t t1 = b0 + 3U;
        data.indices_.insert(data.indices_.end(), {b0, t0, b1, t0, t1, b1});
    }
}

// 单位圆锥（底面 y=base_y、半径 radius、顶点 y=base_y+height），侧面 + 外法线
void appendCone(ow::gfx::MeshData& data, float base_y, float height, float radius, int sides,
                const glm::vec3& color_bottom, const glm::vec3& color_top) {
    const std::uint32_t base = static_cast<std::uint32_t>(data.vertices_.size());
    for (int i = 0; i <= sides; ++i) {
        const float angle = 2.0f * PI * static_cast<float>(i) / static_cast<float>(sides);
        const glm::vec3 radial{std::cos(angle), 0.0f, std::sin(angle)};
        const glm::vec3 normal = glm::normalize(radial * height + glm::vec3(0.0f, radius, 0.0f));
        // 边缘扰动：同一层不同角度半径轻微起伏，避免整齐的圆锥轮廓
        const float wobble =
            0.86f + 0.28f * random01(i * 17 + sides * 131, static_cast<int>(base_y * 100.0f));
        data.vertices_.push_back(
            makeVertex(radial * radius * wobble + glm::vec3(0.0f, base_y, 0.0f), normal,
                       {static_cast<float>(i) / sides, 1.0f}, color_bottom));
        data.vertices_.push_back(
            makeVertex(glm::vec3(0.0f, base_y + height, 0.0f), normal,
                       {static_cast<float>(i) / sides, 0.0f}, color_top));
    }
    for (int i = 0; i < sides; ++i) {
        const std::uint32_t ring0 = base + static_cast<std::uint32_t>(i) * 2U;
        const std::uint32_t apex = ring0 + 1U;
        const std::uint32_t ring1 = ring0 + 2U;
        data.indices_.insert(data.indices_.end(), {ring0, apex, ring1});
    }
}

// 单位冷杉树冠：总高 1、底半径 1，层叠圆锥
ow::gfx::MeshData makeCrownMesh(int variant) {
    ow::gfx::MeshData data;
    const int layers = 4 + variant % 2;
    const int sides = 10 + variant % 3;
    const glm::vec3 dark{0.020f, 0.058f + 0.010f * static_cast<float>(variant % 3), 0.026f};
    const glm::vec3 light{0.052f, 0.115f + 0.015f * static_cast<float>(variant % 2), 0.042f};
    for (int layer = 0; layer < layers; ++layer) {
        const float t = static_cast<float>(layer) / static_cast<float>(layers);
        const float base_y = 0.30f * t;
        const float height = 0.62f - 0.035f * static_cast<float>(layer);
        const float radius = 1.0f - 0.15f * static_cast<float>(layer);
        appendCone(data, base_y, height, radius, sides,
                   glm::mix(dark, light, 0.25f + 0.2f * t),
                   glm::mix(dark, light, 0.65f + 0.15f * t));
    }
    return data;
}

// 低模树冠（远距离 LOD）：2 层 6 边，顶点数约为细节版 1/5
ow::gfx::MeshData makeCrownMeshLow(int variant) {
    ow::gfx::MeshData data;
    const glm::vec3 dark{0.020f, 0.058f + 0.010f * static_cast<float>(variant % 3), 0.026f};
    const glm::vec3 light{0.052f, 0.115f + 0.015f * static_cast<float>(variant % 2), 0.042f};
    for (int layer = 0; layer < 2; ++layer) {
        const float t = static_cast<float>(layer) / 2.0f;
        appendCone(data, 0.30f * t, 0.62f - 0.035f * static_cast<float>(layer),
                   1.0f - 0.15f * static_cast<float>(layer), 6,
                   glm::mix(dark, light, 0.25f + 0.2f * t),
                   glm::mix(dark, light, 0.65f + 0.15f * t));
    }
    return data;
}

// 低模树干（远距离 LOD）：4 段圆柱
ow::gfx::MeshData makeTrunkMeshLow(int variant) {
    ow::gfx::MeshData data;
    const glm::vec3 brown{0.19f + 0.03f * static_cast<float>(variant % 3), 0.145f, 0.105f};
    appendCylinder(data, 1.0f, 0.6f, 4, brown);
    return data;
}

// 单位树干：底半径 1、顶半径 0.6、高 1
ow::gfx::MeshData makeTrunkMesh(int variant) {
    ow::gfx::MeshData data;
    const glm::vec3 brown{0.19f + 0.03f * static_cast<float>(variant % 3), 0.145f, 0.105f};
    appendCylinder(data, 1.0f, 0.6f, 6 + variant % 2, brown);
    return data;
}

// 低模岩石：经纬球 + 顶点扰动，半径 1
ow::gfx::MeshData makeRockMesh(int variant, std::mt19937& rng) {
    ow::gfx::MeshData data;
    const int segments = 7 + variant % 3;
    const int rings = 4 + variant % 2;
    std::uniform_real_distribution<float> jitter(0.72f, 1.18f);
    for (int ring = 0; ring <= rings; ++ring) {
        const float theta = PI * static_cast<float>(ring) / static_cast<float>(rings);
        for (int segment = 0; segment <= segments; ++segment) {
            const float phi = 2.0f * PI * static_cast<float>(segment) /
                              static_cast<float>(segments);
            const glm::vec3 direction{std::sin(theta) * std::cos(phi), std::cos(theta),
                                      std::sin(theta) * std::sin(phi)};
            const float scale = jitter(rng);
            const glm::vec3 position = direction * scale;
            const glm::vec3 normal = glm::normalize(direction / scale);
            // 底部偏苔藓绿，顶部偏灰
            const float moss = glm::clamp(-direction.y, 0.0f, 1.0f);
            const glm::vec3 color = glm::mix(glm::vec3{0.34f, 0.33f, 0.31f},
                                             glm::vec3{0.20f, 0.27f, 0.16f}, moss * 0.55f);
            data.vertices_.push_back(makeVertex(
                position, normal,
                {static_cast<float>(segment) / segments,
                 1.0f - static_cast<float>(ring) / static_cast<float>(rings)},
                color));
        }
    }
    for (int ring = 0; ring < rings; ++ring) {
        for (int segment = 0; segment < segments; ++segment) {
            const std::uint32_t a =
                static_cast<std::uint32_t>(ring * (segments + 1) + segment);
            const std::uint32_t b = a + 1U;
            const std::uint32_t c = a + static_cast<std::uint32_t>(segments + 1);
            const std::uint32_t d = c + 1U;
            data.indices_.insert(data.indices_.end(), {a, c, b, b, c, d});
        }
    }
    return data;
}

// 单位草簇：三片交叉面片（宽 1、高 1），顶点色从根部深绿到叶尖浅绿
ow::gfx::MeshData makeGrassMesh() {
    ow::gfx::MeshData data;
    for (int blade = 0; blade < 3; ++blade) {
        const float angle = PI * static_cast<float>(blade) / 3.0f;
        const glm::vec3 side{std::cos(angle), 0.0f, std::sin(angle)};
        const glm::vec3 normal{0.0f, 1.0f, 0.0f};
        const std::uint32_t base = static_cast<std::uint32_t>(data.vertices_.size());
        const glm::vec3 bottom_color{0.07f, 0.15f, 0.05f};
        const glm::vec3 top_color{0.20f, 0.34f, 0.10f};
        data.vertices_.push_back(makeVertex(side * -0.5f, normal, {0.0f, 1.0f}, bottom_color));
        data.vertices_.push_back(makeVertex(side * 0.5f, normal, {1.0f, 1.0f}, bottom_color));
        data.vertices_.push_back(makeVertex(side * 0.5f + glm::vec3(0.0f, 1.0f, 0.0f), normal,
                                            {1.0f, 0.0f}, top_color));
        data.vertices_.push_back(makeVertex(side * -0.5f + glm::vec3(0.0f, 1.0f, 0.0f), normal,
                                            {0.0f, 0.0f}, top_color));
        data.indices_.insert(data.indices_.end(), {base, base + 1U, base + 2U, base, base + 2U,
                                                   base + 3U});
    }
    return data;
}

// 单位圆盘（y=0、半径 1、法线 +Y），湖面用
ow::gfx::MeshData makeWaterDiskMesh(int sides) {
    ow::gfx::MeshData data;
    data.vertices_.push_back(
        makeVertex(glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f}, {0.5f, 0.5f},
                   glm::vec3{1.0f}));
    for (int i = 0; i <= sides; ++i) {
        const float angle = 2.0f * PI * static_cast<float>(i) / static_cast<float>(sides);
        const glm::vec3 position{std::cos(angle), 0.0f, std::sin(angle)};
        data.vertices_.push_back(makeVertex(position, glm::vec3{0.0f, 1.0f, 0.0f},
                                            {position.x * 0.5f + 0.5f, position.z * 0.5f + 0.5f},
                                            glm::vec3{1.0f}));
    }
    for (int i = 1; i <= sides; ++i) {
        data.indices_.insert(data.indices_.end(),
                             {0U, static_cast<std::uint32_t>(i + 1),
                              static_cast<std::uint32_t>(i)});
    }
    return data;
}

// 散点占位网格：5m 格子内只放一个实例，避免树木穿插
class OccupancyGrid {
public:
    [[nodiscard]] bool tryClaim(float x, float z, float cell_size) {
        const int ix = static_cast<int>(std::floor(x / cell_size));
        const int iz = static_cast<int>(std::floor(z / cell_size));
        const std::int64_t key = static_cast<std::int64_t>(ix) * 100003 +
                                 static_cast<std::int64_t>(iz);
        return cells_.insert(key).second;
    }

private:
    std::unordered_set<std::int64_t> cells_;
};

} // namespace

WorldGeometry buildWorldGeometry(int terrain_segments) {
    WorldGeometry world;
    const int segments = std::max(terrain_segments, 32);
    const float step = (2.0f * kWorldRadius) / static_cast<float>(segments);

    // ===== 地形高度场 =====
    std::vector<float> heights(static_cast<std::size_t>(segments + 1) *
                                   static_cast<std::size_t>(segments + 1),
                               0.0f);
    for (int z = 0; z <= segments; ++z) {
        for (int x = 0; x <= segments; ++x) {
            const float wx = -kWorldRadius + step * static_cast<float>(x);
            const float wz = -kWorldRadius + step * static_cast<float>(z);
            heights[static_cast<std::size_t>(z) * (segments + 1) + x] =
                terrainHeightVisual(wx, wz);
        }
    }
    const auto heightAt = [&](int x, int z) {
        const int cx = std::clamp(x, 0, segments);
        const int cz = std::clamp(z, 0, segments);
        return heights[static_cast<std::size_t>(cz) * (segments + 1) + cx];
    };

    const glm::vec3 grass_color{0.145f, 0.235f, 0.085f};
    const glm::vec3 rock_color{0.27f, 0.26f, 0.23f};
    const glm::vec3 sand_color{0.40f, 0.36f, 0.26f};
    const glm::vec3 snow_color{0.62f, 0.66f, 0.74f};
    const glm::vec3 dirt_color{0.14f, 0.11f, 0.08f};

    world.terrain.vertices_.reserve(static_cast<std::size_t>(segments + 1) *
                                    static_cast<std::size_t>(segments + 1));
    for (int z = 0; z <= segments; ++z) {
        for (int x = 0; x <= segments; ++x) {
            const float wx = -kWorldRadius + step * static_cast<float>(x);
            const float wz = -kWorldRadius + step * static_cast<float>(z);
            const float height = heightAt(x, z);
            const float slope_x = (heightAt(x + 1, z) - heightAt(x - 1, z)) / (2.0f * step);
            const float slope_z = (heightAt(x, z + 1) - heightAt(x, z - 1)) / (2.0f * step);
            const glm::vec3 normal = glm::normalize(glm::vec3(-slope_x, 1.0f, -slope_z));
            const float slope = 1.0f - glm::clamp(normal.y, 0.0f, 1.0f);

            glm::vec4 blend = terrainBlendSlope(wx, wz, height, slope);
            // 高海拔草地稀少：把草权重压掉，露出岩石
            if (height > 24.0f) {
                blend.x *= std::clamp(1.0f - (height - 24.0f) / 30.0f, 0.15f, 1.0f);
                const float sum = blend.x + blend.y + blend.z + blend.w;
                if (sum > 1.0f) {
                    blend /= sum;
                }
            }
            const float dirt =
                std::max(0.0f, 1.0f - (blend.x + blend.y + blend.z + blend.w));
            glm::vec3 color = grass_color * blend.x + rock_color * blend.y +
                              sand_color * blend.z + snow_color * blend.w +
                              dirt_color * dirt;
            color *= 0.97f + 0.03f * random01(x, z);

            world.terrain.vertices_.push_back(makeVertex(
                {wx, height, wz}, normal, {wx / 7.0f, wz / 7.0f}, color));
        }
    }
    const std::uint32_t stride = static_cast<std::uint32_t>(segments + 1);
    world.terrain.indices_.reserve(static_cast<std::size_t>(segments) * segments * 6U);
    for (int z = 0; z < segments; ++z) {
        for (int x = 0; x < segments; ++x) {
            const std::uint32_t a = static_cast<std::uint32_t>(z) * stride +
                                    static_cast<std::uint32_t>(x);
            const std::uint32_t b = a + 1U;
            const std::uint32_t d = a + stride;
            const std::uint32_t c = d + 1U;
            // 从 +Y 俯视逆时针：A→D→B / D→C→B
            world.terrain.indices_.insert(world.terrain.indices_.end(),
                                          {a, d, b, d, c, b});
        }
    }
    world.terrain_vertices = world.terrain.vertices_.size();

    // ===== 树木 =====
    std::mt19937 rng(0x5EED2026U);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    std::vector<ow::gfx::MeshData> crown_variants;
    std::vector<ow::gfx::MeshData> trunk_variants;
    for (int i = 0; i < 5; ++i) {
        crown_variants.push_back(makeCrownMesh(i));
    }
    for (int i = 0; i < 3; ++i) {
        trunk_variants.push_back(makeTrunkMesh(i));
    }

    ow::gfx::MeshBatcher trunk_batcher;
    ow::gfx::MeshBatcher crown_batcher;
    ow::gfx::MeshBatcher trunk_lod_batcher;
    ow::gfx::MeshBatcher crown_lod_batcher;
    OccupancyGrid tree_cells;
    constexpr int TREE_TARGET = 2400;
    constexpr int TREE_ATTEMPTS = 30000;
    for (int attempt = 0; attempt < TREE_ATTEMPTS && static_cast<int>(world.tree_count) < TREE_TARGET;
         ++attempt) {
        const float x = (uniform(rng) * 2.0f - 1.0f) * (kWorldRadius - 8.0f);
        const float z = (uniform(rng) * 2.0f - 1.0f) * (kWorldRadius - 8.0f);
        if (forestDensity(x, z) < 0.35f) {
            continue;
        }
        if (lakeDistance(x, z) < 1.18f) {
            continue;
        }
        if (!tree_cells.tryClaim(x, z, 4.0f)) {
            continue;
        }

        const float ground = terrainHeightVisual(x, z);
        const float trunk_height = 5.5f + uniform(rng) * 3.0f;
        const float trunk_radius = 0.22f + uniform(rng) * 0.16f;
        const float crown_height = 11.0f + uniform(rng) * 5.5f;
        const float crown_radius = 2.8f + uniform(rng) * 1.7f;
        const float yaw = uniform(rng) * 2.0f * PI;

        glm::mat4 base = glm::translate(glm::mat4(1.0f), {x, ground - 0.15f, z});
        base = glm::rotate(base, yaw, glm::vec3{0.0f, 1.0f, 0.0f});
        // 轻微倾斜：避免整片森林像立正的圣诞树
        base = glm::rotate(base, (uniform(rng) - 0.5f) * 0.10f, glm::vec3{1.0f, 0.0f, 0.0f});
        base = glm::rotate(base, (uniform(rng) - 0.5f) * 0.10f, glm::vec3{0.0f, 0.0f, 1.0f});

        const int trunk_variant = static_cast<int>(uniform(rng) * 3.0f) % 3;
        const int crown_variant = static_cast<int>(uniform(rng) * 5.0f) % 5;
        const glm::mat4 trunk_transform =
            base * glm::scale(glm::mat4(1.0f), {trunk_radius, trunk_height, trunk_radius});
        const glm::mat4 crown_transform =
            base * glm::translate(glm::mat4(1.0f), {0.0f, trunk_height * 0.22f, 0.0f}) *
            glm::scale(glm::mat4(1.0f), {crown_radius, crown_height, crown_radius});
        trunk_batcher.add(trunk_variants[static_cast<std::size_t>(trunk_variant)],
                          trunk_transform);
        crown_batcher.add(crown_variants[static_cast<std::size_t>(crown_variant)],
                          crown_transform);
        // 远距离 LOD：同一变换的低模网格
        trunk_lod_batcher.add(makeTrunkMeshLow(trunk_variant), trunk_transform);
        crown_lod_batcher.add(makeCrownMeshLow(crown_variant), crown_transform);
        world.trees.push_back(TreeInstance{trunk_transform, crown_transform, trunk_variant,
                                           crown_variant});
        ++world.tree_count;
    }
    world.trunks = trunk_batcher.take();
    world.crowns = crown_batcher.take();
    world.trunks_lod = trunk_lod_batcher.take();
    world.crowns_lod = crown_lod_batcher.take();
    // 逐树 LOD：变体网格（高模/低模）输出给 demo 创建每树实体
    world.trunk_variants = trunk_variants;
    world.crown_variants = crown_variants;
    for (int i = 0; i < 3; ++i) {
        world.trunk_variants_lod.push_back(makeTrunkMeshLow(i));
    }
    for (int i = 0; i < 5; ++i) {
        world.crown_variants_lod.push_back(makeCrownMeshLow(i));
    }

    // ===== 岩石 =====
    std::vector<ow::gfx::MeshData> rock_variants;
    for (int i = 0; i < 4; ++i) {
        rock_variants.push_back(makeRockMesh(i, rng));
    }
    ow::gfx::MeshBatcher rock_batcher;
    OccupancyGrid rock_cells;
    constexpr int ROCK_TARGET = 340;
    constexpr int ROCK_ATTEMPTS = 12000;
    for (int attempt = 0; attempt < ROCK_ATTEMPTS && static_cast<int>(world.rock_count) < ROCK_TARGET;
         ++attempt) {
        const float x = (uniform(rng) * 2.0f - 1.0f) * (kWorldRadius - 6.0f);
        const float z = (uniform(rng) * 2.0f - 1.0f) * (kWorldRadius - 6.0f);
        if (lakeDistance(x, z) < 1.05f) {
            continue;
        }
        const float slope = terrainSlope(x, z);
        const float density = forestDensity(x, z);
        if (slope < 0.12f && density > 0.28f) {
            continue;  // 平缓林地中心不放岩石
        }
        if (!rock_cells.tryClaim(x, z, 8.0f)) {
            continue;
        }
        const float radius = 0.5f + uniform(rng) * 1.9f;
        const float ground = terrainHeightVisual(x, z);
        glm::mat4 transform = glm::translate(glm::mat4(1.0f),
                                             {x, ground - radius * 0.35f, z});
        transform = glm::rotate(transform, uniform(rng) * 2.0f * PI, {0.0f, 1.0f, 0.0f});
        transform = glm::rotate(transform, (uniform(rng) - 0.5f) * 0.5f, {1.0f, 0.0f, 0.0f});
        transform = glm::scale(transform, {radius, radius * (0.6f + uniform(rng) * 0.5f), radius});
        const int variant = static_cast<int>(uniform(rng) * 4.0f) % 4;
        rock_batcher.add(rock_variants[static_cast<std::size_t>(variant)], transform);
        ++world.rock_count;
    }
    world.rocks = rock_batcher.take();

    // ===== 草簇 =====
    const ow::gfx::MeshData grass_mesh = makeGrassMesh();
    ow::gfx::MeshBatcher grass_batcher;
    OccupancyGrid grass_cells;
    constexpr int GRASS_TARGET = 11000;
    constexpr int GRASS_ATTEMPTS = 45000;
    for (int attempt = 0;
         attempt < GRASS_ATTEMPTS && static_cast<int>(world.grass_count) < GRASS_TARGET;
         ++attempt) {
        // 草只铺在相机巡游范围（±220m），远处靠地形顶点色
        const float x = (uniform(rng) * 2.0f - 1.0f) * 220.0f;
        const float z = (uniform(rng) * 2.0f - 1.0f) * 220.0f;
        if (underLake(x, z) || lakeDistance(x, z) < 1.02f) {
            continue;
        }
        if (meadowDensity(x, z) < 0.22f || terrainSlope(x, z) > 0.50f) {
            continue;
        }
        if (!grass_cells.tryClaim(x, z, 2.5f)) {
            continue;
        }
        const float height = 0.8f + uniform(rng) * 1.0f;
        const float width = 1.0f + uniform(rng) * 1.2f;
        glm::mat4 transform =
            glm::translate(glm::mat4(1.0f), {x, terrainHeightVisual(x, z) - 0.05f, z});
        transform = glm::rotate(transform, uniform(rng) * 2.0f * PI, {0.0f, 1.0f, 0.0f});
        transform = glm::scale(transform, {width, height, width});
        grass_batcher.add(grass_mesh, transform);
        ++world.grass_count;
    }
    world.grass = grass_batcher.take();

    world.water = makeWaterDiskMesh(72);
    return world;
}

} // namespace forest_demo
