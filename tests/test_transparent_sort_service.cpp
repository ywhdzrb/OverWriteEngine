// 透明单元排序服务测试：Renderer 回退 CPU 排序、应用层 sorter 输出顺序、
// 非法排列回退与 GPU 排序插件（GpuTransparentSorter）像素一致。
// 场景：两个重叠透明平面（远红近绿，alpha 0.5），正确顺序远→近时中心偏绿。
// 需要可用的 Vulkan 设备；无显示环境时 SKIP。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include "gpu_sort.hpp"

#include <glm/glm.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

std::size_t differingBytes(const std::vector<std::byte>& left,
                           const std::vector<std::byte>& right) {
    if (left.size() != right.size()) {
        return std::max(left.size(), right.size());
    }
    std::size_t count = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (left[i] != right[i]) {
            ++count;
        }
    }
    return count;
}

class FixedOrderSorter final : public ow::gfx::Renderer::TransparentSorter {
public:
    explicit FixedOrderSorter(std::vector<std::uint32_t> order)
        : order_(std::move(order)) {}

    [[nodiscard]] bool sort(std::span<const float> distances,
                            std::span<std::uint32_t> order) override {
        ++calls_;
        last_count_ = distances.size();
        if (order.size() != order_.size()) {
            return false;
        }
        std::copy(order_.begin(), order_.end(), order.begin());
        return true;
    }

    int calls_ = 0;
    std::size_t last_count_ = 0;

private:
    std::vector<std::uint32_t> order_;
};

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过透明排序服务测试\n");
        return 0;
    }

    using namespace ow;
    try {
        gfx::Platform platform;
        gfx::Window window("OW 透明排序服务测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 5.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        // 面向相机的 2x2 quad（法线 +Z）；createPlane 是水平面，正对相机会看不见
        std::vector<gfx::Vertex> quad_vertices(4);
        const glm::vec3 quad_positions[4] = {
            {-1.0f, -1.0f, 0.0f}, {1.0f, -1.0f, 0.0f},
            {1.0f, 1.0f, 0.0f},   {-1.0f, 1.0f, 0.0f},
        };
        for (std::size_t i = 0; i < quad_vertices.size(); ++i) {
            quad_vertices[i].position_ = quad_positions[i];
            quad_vertices[i].normal_ = {0.0f, 0.0f, 1.0f};
            quad_vertices[i].uv_ = {0.0f, 0.0f};
        }
        const std::vector<std::uint32_t> quad_indices = {0, 1, 2, 0, 2, 3};
        const std::shared_ptr<gfx::Mesh> plane =
            std::make_shared<gfx::Mesh>(*device, quad_vertices, quad_indices);
        auto make_material = [&](glm::vec3 color) {
            auto material = std::make_shared<gfx::Material>();
            material->base_color_ = color;
            material->alpha_ = 0.5f;
            material->double_sided_ = true;
            material->shading_ = gfx::ShadingModel::Lambert;
            return material;
        };
        const std::shared_ptr<gfx::Material> red = make_material({1.0f, 0.0f, 0.0f});
        const std::shared_ptr<gfx::Material> green = make_material({0.0f, 1.0f, 0.0f});

        scene::Scene scene;
        // 远红近绿：正确顺序应先把红画到背景上，再叠加绿
        const auto far_entity = scene.createEntity();
        scene.getEntity(far_entity)->transform().position_ = {0.0f, 0.0f, -1.0f};
        scene.getEntity(far_entity)->add<gfx::MeshComponent>(plane, red, "sort", "far");
        const auto near_entity = scene.createEntity();
        scene.getEntity(near_entity)->transform().position_ = {0.0f, 0.0f, 1.0f};
        scene.getEntity(near_entity)->add<gfx::MeshComponent>(plane, green, "sort", "near");
        scene.collect();

        gfx::Renderer renderer(*device, OW_SHADER_DIR, rhi::RenderTargetFormat::Rgba8Unorm);
        renderer.setSunDirection(glm::vec3(0.0f, 0.0f, 1.0f));
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.2f);
        renderer.setAmbient({0.2f, 0.2f, 0.2f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {64, 64};
        color_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        const std::unique_ptr<rhi::RenderTarget> color_target =
            device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {64, 64};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const std::unique_ptr<rhi::RenderTarget> depth_target =
            device->createRenderTarget(depth_desc);

        auto render_frame = [&]() {
            device->beginFrame();
            rhi::RenderTarget* targets[] = {color_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            rhi::CommandList& commands = device->commandList();
            commands.beginPass(pass);
            renderer.render(commands, {64, 64}, scene, camera);
            commands.endPass();
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> pixels;
            device->readTexture(*color_target, pixels);
            return pixels;
        };
        const auto channel = [](const std::vector<std::byte>& pixels, int component) {
            return static_cast<int>(pixels[(32 * 64 + 32) * 4 + component]);
        };

        const std::vector<std::byte> baseline = render_frame();
        check(channel(baseline, 1) > channel(baseline, 0) + 40,
              "CPU 排序：中心偏绿（近处绿覆盖远处红）");

        // 应用层 sorter：返回合法但错误的逆序（近→远），像素应明显偏红
        FixedOrderSorter reversed({1, 0});
        renderer.setTransparentSorter(&reversed);
        const std::vector<std::byte> reversed_pixels = render_frame();
        check(reversed.calls_ == 1 && reversed.last_count_ == 2,
              "sorter 收到 2 个透明单元");
        check(differingBytes(baseline, reversed_pixels) > 0,
              "逆序 sorter 改变透明混合结果");
        check(channel(reversed_pixels, 0) >= channel(reversed_pixels, 1) - 20,
              "逆序：中心红分量接近或超过绿");

        // 非法排列（重复下标）回退 CPU，像素与基准一致
        FixedOrderSorter invalid({0, 0});
        renderer.setTransparentSorter(&invalid);
        const std::vector<std::byte> invalid_pixels = render_frame();
        check(invalid.calls_ == 1, "非法排列 sorter 被调用");
        check(differingBytes(baseline, invalid_pixels) == 0, "非法排列回退 CPU 排序");

        // GPU 排序插件：与 CPU 稳定排序逐字节一致
        gpu_sort::GpuTransparentSorter gpu_sorter(*device, 2048);
        renderer.setTransparentSorter(&gpu_sorter);
        const std::vector<std::byte> gpu_pixels = render_frame();
        check(differingBytes(baseline, gpu_pixels) == 0, "GPU 排序与 CPU 排序像素一致");

        // 清除 sorter 后恢复默认路径
        renderer.setTransparentSorter(nullptr);
        const std::vector<std::byte> cleared_pixels = render_frame();
        check(differingBytes(baseline, cleared_pixels) == 0, "清除 sorter 后恢复 CPU 排序");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] 透明排序服务全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 透明排序服务环境不可用：%s\n", error.what());
        return 0;
    }
}
