// 多网格 SDF 合并验证（CPU）：
// 地面平面（白）+ 立方体（红）→ 世界 [-8,8]^3、24^3 体素；
// 断言最近距离与最近实例 albedo（地面白、立方体红）。
// 运行方式：ctest --test-dir build -R test_scene_sdf --output-on-failure

#include <cmath>
#include <cstdio>
#include <vector>

#include "ow/gfx/sdf.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* name) {
    if (condition) {
        std::printf("[OK] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++g_failures;
    }
}

std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makeGround() {
    std::vector<ow::gfx::Vertex> vertices(4);
    vertices[0].position_ = {-3.0f, 0.0f, -3.0f};
    vertices[1].position_ = {3.0f, 0.0f, -3.0f};
    vertices[2].position_ = {3.0f, 0.0f, 3.0f};
    vertices[3].position_ = {-3.0f, 0.0f, 3.0f};
    const std::vector<std::uint32_t> indices = {0, 1, 2, 0, 2, 3};
    return {vertices, indices};
}

std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makeCube() {
    std::vector<ow::gfx::Vertex> vertices(8);
    const float h = 0.5f;
    for (int i = 0; i < 8; ++i) {
        vertices[i].position_ = {((i & 1) ? h : -h), 1.0f + ((i & 2) ? h : -h),
                                 ((i & 4) ? h : -h)};
    }
    const std::vector<std::uint32_t> indices = {
        0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
        2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5,
    };
    return {vertices, indices};
}

float voxelChannel(const ow::gfx::SdfVolume& volume, int x, int y, int z, int channel) {
    const std::size_t index =
        ((static_cast<std::size_t>(z) * volume.resolution_ + y) * volume.resolution_ + x) * 4U;
    return volume.pixels_[index + static_cast<std::size_t>(channel)];
}

} // namespace

int main() {
    using namespace ow;

    auto [ground_vertices, ground_indices] = makeGround();
    auto [cube_vertices, cube_indices] = makeCube();

    std::vector<gfx::SdfMeshInstance> instances;
    instances.push_back(gfx::SdfMeshInstance{
        ground_vertices, ground_indices, glm::mat4(1.0f), glm::vec3(1.0f)});
    instances.push_back(gfx::SdfMeshInstance{
        cube_vertices, cube_indices, glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f)});

    const gfx::SdfVolume volume =
        gfx::buildSceneSdf(instances, glm::vec3(-8.0f), glm::vec3(8.0f), 24);
    check(volume.resolution_ == 24 && volume.pixels_.size() == 24 * 24 * 24 * 4,
          "场景 SDF 体素尺寸 24^3");

    // 地面表面附近体素（y≈0 层，x/z 在地面内）：距离小、albedo 白
    const int mid = 12;
    const float ground_distance = voxelChannel(volume, mid, mid, mid, 0);
    std::printf("[INFO] 地面层距离=%.4f 立方体中心距离=%.4f 角落距离=%.4f\n", ground_distance,
                voxelChannel(volume, mid, 13, mid, 0), voxelChannel(volume, 23, 23, 23, 0));
    check(ground_distance < 0.5f, "地面附近体素距离小");
    check(voxelChannel(volume, mid, mid, mid, 1) > 0.9f, "地面体素 albedo 为白色");

    // 立方体中心体素（世界约 (0,1,0)）：距离在立方体内部/表面附近、albedo 红
    const float cube_distance = voxelChannel(volume, mid, 13, mid, 0);
    check(cube_distance < 0.5f, "立方体中心体素距离小于半边长");
    check(voxelChannel(volume, mid, 13, mid, 1) > 0.9f &&
              voxelChannel(volume, mid, 13, mid, 2) < 0.1f,
          "立方体体素 albedo 为红色（取最近实例）");

    // 远处角落：距离大
    check(voxelChannel(volume, 23, 23, 23, 0) > 1.0f, "远处角落距离大");

    if (g_failures == 0) {
        std::printf("[OK] scene_sdf 全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
