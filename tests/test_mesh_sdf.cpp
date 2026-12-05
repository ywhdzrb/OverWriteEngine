// mesh → SDF 体素化数学验证（纯 CPU，无 GPU 依赖）：
// 单位立方体（边长 1，±0.5）→ 16^3 体素，断言中心/表面/远处距离与 albedo 通道。
// 运行方式：ctest --test-dir build -R test_mesh_sdf --output-on-failure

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

// 单位立方体（±0.5，12 三角形）
std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makeCube() {
    std::vector<ow::gfx::Vertex> vertices(8);
    const float h = 0.5f;
    for (int i = 0; i < 8; ++i) {
        vertices[i].position_ = {((i & 1) ? h : -h), ((i & 2) ? h : -h), ((i & 4) ? h : -h)};
    }
    const std::vector<std::uint32_t> indices = {
        0, 2, 1, 1, 2, 3,  // -Z
        4, 5, 6, 5, 7, 6,  // +Z
        0, 1, 4, 1, 5, 4,  // -Y
        2, 6, 3, 3, 6, 7,  // +Y
        0, 4, 2, 2, 4, 6,  // -X
        1, 3, 5, 3, 7, 5,  // +X
    };
    return {vertices, indices};
}

float sample(const ow::gfx::SdfVolume& volume, int x, int y, int z, int channel) {
    const std::size_t index =
        ((static_cast<std::size_t>(z) * volume.resolution_ + y) * volume.resolution_ + x) * 4U;
    return volume.pixels_[index + static_cast<std::size_t>(channel)];
}

} // namespace

int main() {
    using namespace ow;

    auto [vertices, indices] = makeCube();
    const gfx::SdfVolume volume = gfx::buildMeshSdf(vertices, indices, glm::vec3(-1.0f),
                                                    glm::vec3(1.0f), 16, glm::vec3(1.0f, 0.0f, 0.0f));
    check(volume.resolution_ == 16 && volume.pixels_.size() == 16 * 16 * 16 * 4,
          "SDF 体素数据尺寸 16^3 x RGBA");

    // 中心体素：到立方体表面距离约 0.44-0.5
    const int mid = 8;
    const float center_distance = sample(volume, mid, mid, mid, 0);
    std::printf("[INFO] 中心距离=%.4f 角落距离=%.4f 表面距离=%.4f\n", center_distance,
                sample(volume, 15, 15, 15, 0), sample(volume, 12, mid, mid, 0));
    check(center_distance > 0.30f && center_distance < 0.65f, "中心体素距离约等于半边长");

    // 角落体素：离表面更远
    check(sample(volume, 15, 15, 15, 0) > 0.5f, "角落体素距离大于中心");

    // 表面附近体素（x=0.5 处）：距离很小
    const float surface_distance = sample(volume, 12, mid, mid, 0);
    check(surface_distance < 0.2f, "表面附近体素距离接近 0");

    // albedo 通道
    check(std::abs(sample(volume, mid, mid, mid, 1) - 1.0f) < 1e-5f &&
              std::abs(sample(volume, mid, mid, mid, 2)) < 1e-5f,
          "albedo 通道记录传入颜色（红）");

    // 非法输入
    bool threw = false;
    try {
        (void)gfx::buildMeshSdf(vertices, indices, glm::vec3(1.0f), glm::vec3(-1.0f), 16);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "无效包围盒抛异常");

    if (g_failures == 0) {
        std::printf("[OK] mesh_sdf 全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
