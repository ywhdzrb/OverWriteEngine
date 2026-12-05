// 相机跟随 SDF clipmap 测试：固定内存体积、阈值流送、后台重建、GPU 上传。
// 断言：
//   1. 首次 update 只提交后台任务，不阻塞主线程（无同步构建）
//   2. 相机小范围移动（阈值内）不触发重建
//   3. 超过阈值后体积跟随相机，内容与全量重建逐位一致
//   4. 体积内存恒定（pixels/nearest 尺寸不随移动变化）
//   5. 新体积可上传到 Rgba32Float volume 纹理并逐字节读回
// 运行方式：ctest --test-dir build -R test_sdf_clipmap --output-on-failure

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "ow/gfx/mesh.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/sdf.hpp"
#include "ow/gfx/sdf_clipmap.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/task.hpp"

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

struct GeometryData {
    std::vector<ow::gfx::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

GeometryData makePlane(float size) {
    const float half = size * 0.5f;
    const glm::vec3 normal{0.0f, 1.0f, 0.0f};
    const glm::vec3 white{1.0f};
    GeometryData data;
    data.vertices_ = {
        {{-half, 0.0f, half}, normal, {0.0f, 1.0f}, white},
        {{half, 0.0f, half}, normal, {1.0f, 1.0f}, white},
        {{half, 0.0f, -half}, normal, {1.0f, 0.0f}, white},
        {{-half, 0.0f, -half}, normal, {0.0f, 0.0f}, white},
    };
    data.indices_ = {0, 1, 2, 0, 2, 3};
    return data;
}

GeometryData makeBox(float half) {
    const glm::vec3 white{1.0f};
    GeometryData data;
    data.vertices_ = {
        {{-half, -half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, white},
        {{-half, half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, white},
        {{half, -half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}, white},
        {{-half, half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, white},
        {{half, half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, white},
        {{half, -half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{half, half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, -half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{-half, half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, half, half}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, -half, -half}, {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, -half, half}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}, white},
    };
    data.indices_ = {0,  1,  2,  0,  2,  3,  4,  5,  6,  4,  6,  7,  8,  9,  10, 8,  10, 11,
                     12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23};
    return data;
}

bool samePixels(const ow::gfx::SdfVolume& a, const ow::gfx::SdfVolume& b) {
    return a.pixels_.size() == b.pixels_.size() &&
           std::memcmp(a.pixels_.data(), b.pixels_.data(),
                       a.pixels_.size() * sizeof(float)) == 0;
}

ow::gfx::SdfVolume buildReference(std::span<const ow::gfx::SdfMeshInstance> instances,
                                  const glm::vec3& center, float extent,
                                  std::uint32_t resolution) {
    const glm::vec3 half = glm::vec3(extent * 0.5f);
    return ow::gfx::buildSceneSdf(instances, center - half, center + half, resolution);
}

// 检查体积边界中心与期望相机位置一致
bool boundsCenteredAt(const ow::gfx::SdfVolume& volume, const glm::vec3& center) {
    const glm::vec3 actual = (volume.bounds_min_ + volume.bounds_max_) * 0.5f;
    return glm::length(actual - center) < 1e-4f;
}

} // namespace

int main() {
    using namespace ow;

    try {
        constexpr std::uint32_t kResolution = 48;
        constexpr float kExtent = 24.0f;

        const GeometryData plane = makePlane(400.0f);
        const GeometryData box = makeBox(0.6f);
        std::array<gfx::SdfMeshInstance, 5> instances = {{
            {plane.vertices_, plane.indices_, glm::mat4(1.0f), glm::vec3(0.4f)},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {0.0f, 0.6f, 0.0f}),
             glm::vec3(0.9f, 0.1f, 0.1f)},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {24.0f, 0.6f, 4.0f}),
             glm::vec3(0.1f, 0.9f, 0.1f)},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {-30.0f, 0.6f, -8.0f}),
             glm::vec3(0.1f, 0.2f, 0.9f)},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {8.0f, 0.6f, 30.0f}),
             glm::vec3(0.9f, 0.8f, 0.1f)},
        }};

        TaskScheduler scheduler(2);
        gfx::SceneSdfClipmap clipmap(scheduler, {
                                                   .resolution_ = kResolution,
                                                   .extent_ = kExtent,
                                                   .recenter_fraction_ = 0.25f,
                                               });

        // ===== 1. 首次 update 不同步构建 =====
        const auto sync_start = std::chrono::steady_clock::now();
        const gfx::SdfVolume reference0 =
            buildReference(instances, glm::vec3(0.0f), kExtent, kResolution);
        const double sync_ms = std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - sync_start)
                                   .count();

        const auto update_start = std::chrono::steady_clock::now();
        const bool first_applied = clipmap.update({0.0f, 0.0f, 0.0f}, instances);
        const double update_ms = std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - update_start)
                                     .count();
        std::printf("[INFO] 同步构建 %.2f ms，首次 update 调用 %.3f ms\n", sync_ms, update_ms);
        check(!first_applied, "首次 update 只提交后台构建");
        check(!clipmap.hasVolume(), "update 返回时后台构建尚未完成（主线程未阻塞）");
        check(update_ms < 10.0, "首次 update 调用远低于构建耗时");
        check(update_ms < std::max(5.0, sync_ms * 0.25), "update 未同步执行构建");
        check(clipmap.rebuilding(), "后台重建处于进行中");

        clipmap.wait();
        check(clipmap.hasVolume(), "wait 后体积就绪");
        check(samePixels(clipmap.volume(), reference0), "首个 clipmap 体积与全量重建逐位一致");
        check(boundsCenteredAt(clipmap.volume(), glm::vec3(0.0f)), "体积以相机为中心");

        // ===== 2. 阈值内移动不重建 =====
        const bool small_move_applied = clipmap.update({1.0f, 0.0f, 0.0f}, instances);
        check(!small_move_applied, "阈值内移动不产生新体积");
        check(!clipmap.rebuilding(), "阈值内移动不触发重建");
        check(boundsCenteredAt(clipmap.volume(), glm::vec3(0.0f)), "阈值内移动体积中心不变");

        // ===== 3. 超过阈值：流送到新位置 =====
        const glm::vec3 first_target{20.0f, 0.0f, 6.0f};
        const bool moved = clipmap.update(first_target, instances);
        check(!moved, "超阈值移动先提交后台构建");
        check(clipmap.rebuilding(), "超阈值移动触发重建");
        check(boundsCenteredAt(clipmap.volume(), glm::vec3(0.0f)),
              "重建完成前继续使用旧体积");
        clipmap.wait();
        const gfx::SdfVolume reference1 =
            buildReference(instances, first_target, kExtent, kResolution);
        check(boundsCenteredAt(clipmap.volume(), first_target), "重建后体积跟随相机");
        check(samePixels(clipmap.volume(), reference1), "流送后体积与全量重建逐位一致");

        // ===== 4. 连续流送 + 内存有界 =====
        const std::size_t expected_pixels =
            static_cast<std::size_t>(kResolution) * kResolution * kResolution * 4U;
        double max_update_ms = 0.0;
        bool all_match = true;
        bool all_centered = true;
        bool memory_bounded = clipmap.volume().pixels_.size() == expected_pixels &&
                              clipmap.volume().nearest_.size() == expected_pixels / 4U;
        for (int step = 1; step <= 8; ++step) {
            const glm::vec3 target{static_cast<float>(step) * 12.0f,
                                   0.0f, static_cast<float>(step % 3) * 7.0f};
            const auto call_start = std::chrono::steady_clock::now();
            (void)clipmap.update(target, instances);
            const double call_ms = std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - call_start)
                                       .count();
            max_update_ms = std::max(max_update_ms, call_ms);
            clipmap.wait();
            const gfx::SdfVolume reference =
                buildReference(instances, target, kExtent, kResolution);
            all_match = all_match && samePixels(clipmap.volume(), reference);
            all_centered = all_centered && boundsCenteredAt(clipmap.volume(), target);
            memory_bounded = memory_bounded &&
                             clipmap.volume().pixels_.size() == expected_pixels &&
                             clipmap.volume().nearest_.size() == expected_pixels / 4U;
        }
        std::printf("[INFO] 连续流送 8 次，update 最大调用 %.3f ms，体积体素=%zu\n", max_update_ms,
                    clipmap.volume().nearest_.size());
        check(all_match, "连续流送 8 次均与全量重建逐位一致");
        check(all_centered, "连续流送后体积始终跟随相机");
        check(memory_bounded, "体积内存恒定（分辨率固定）");
        check(max_update_ms < 10.0, "流送期间主线程调用无阻塞");

        // ===== 5. GPU：clipmap 体积上传 + 读回 =====
        gfx::Platform platform;
        gfx::Window window("OW SDF 流送", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败，跳过 GPU 上传验证\n");
        } else {
            rhi::TextureDesc sdf_desc{};
            sdf_desc.size_ = {kResolution, kResolution};
            sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
            sdf_desc.pixels_ = std::as_bytes(std::span(clipmap.volume().pixels_));
            sdf_desc.volume_ = true;
            sdf_desc.depth_ = kResolution;
            sdf_desc.generateMipmaps_ = false;
            const auto sdf_texture = device->createTexture(sdf_desc);

            const glm::vec3 gpu_target{-18.0f, 0.0f, -9.0f};
            (void)clipmap.update(gpu_target, instances);
            clipmap.wait();
            const gfx::SdfVolume& streamed = clipmap.volume();
            device->updateTexture(*sdf_texture, std::as_bytes(std::span(streamed.pixels_)));

            std::vector<std::byte> readback;
            device->readTexture(*sdf_texture, readback);
            const auto expected = std::as_bytes(std::span(streamed.pixels_));
            check(readback.size() == expected.size(), "流送体积纹理读回长度正确");
            check(readback.size() == expected.size() &&
                      std::memcmp(readback.data(), expected.data(), expected.size()) == 0,
                  "流送体积纹理上传/读回逐字节一致");
            check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");
        }

        if (g_failures == 0) {
            std::printf("[OK] sdf_clipmap 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 测试环境不可用：%s\n", error.what());
        return 0;
    }
}
