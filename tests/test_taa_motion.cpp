// TAA 运动矢量测试：Renderer::renderVelocity 生成屏幕空间速度。
// 立方体从 x=-2 移到 x=+2：第一帧速度为 0，第二帧在立方体像素上速度为正 x。
// 离屏读回 Rgba16Float 速度缓冲，解码半浮点断言。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/taa.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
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

float halfToFloat(std::uint16_t half) {
    const std::uint32_t sign = static_cast<std::uint32_t>(half >> 15U) & 1U;
    const std::uint32_t exponent = static_cast<std::uint32_t>(half >> 10U) & 0x1FU;
    const std::uint32_t mantissa = static_cast<std::uint32_t>(half) & 0x3FFU;
    float value = 0.0f;
    if (exponent == 0U) {
        value = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 31U) {
        value = mantissa == 0U ? INFINITY : NAN;
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400U), static_cast<int>(exponent) - 25);
    }
    return sign != 0U ? -value : value;
}

glm::vec2 sampleVelocity(const std::vector<std::byte>& pixels, float world_x, float world_y,
                         const glm::mat4& view_projection) {
    const glm::vec4 clip = view_projection * glm::vec4(world_x, world_y, 0.0f, 1.0f);
    if (clip.w == 0.0f) {
        return {0.0f, 0.0f};
    }
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    const int x = static_cast<int>((ndc.x * 0.5f + 0.5f) * 128.0f);
    const int y = static_cast<int>((0.5f + ndc.y * 0.5f) * 128.0f);
    if (x < 0 || y < 0 || x >= 128 || y >= 128) {
        return {0.0f, 0.0f};
    }
    const std::size_t index =
        (static_cast<std::size_t>(y) * 128U + static_cast<std::size_t>(x)) * 8U;
    std::uint16_t rg[2]{};
    std::memcpy(rg, pixels.data() + index, sizeof(rg));
    return {halfToFloat(rg[0]), halfToFloat(rg[1])};
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW TAA 速度测试", 128, 128);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 10.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    scene::Scene scene;
    const auto cube = gfx::Mesh::createCube(*device);
    auto material = std::make_shared<gfx::Material>();
    material->base_color_ = glm::vec3(1.0f);
    const auto entity = scene.createEntity();
    scene.getEntity(entity)->transform().position_ = {-2.0f, 0.0f, 0.0f};
    scene.getEntity(entity)->add<gfx::MeshComponent>(cube, material, "cube", "mat");

    gfx::Renderer renderer(*device, OW_SHADER_DIR,
                           rhi::RenderTargetFormat::Rgba16Float);
    rhi::RenderTargetDesc velocity_desc{};
    velocity_desc.size_ = {128, 128};
    velocity_desc.format_ = rhi::RenderTargetFormat::Rgba16Float;
    const auto velocity_target = device->createRenderTarget(velocity_desc);

    const auto run_velocity = [&]() {
        (void)device->beginFrame();
        renderer.renderVelocity(device->commandList(), *velocity_target, scene, camera);
        device->endFrame();
        device->waitIdle();
        std::vector<std::byte> pixels;
        device->readTexture(*velocity_target, pixels);
        return pixels;
    };

    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();

    // 第一帧：没有历史，速度为 0
    const std::vector<std::byte> first = run_velocity();
    const glm::vec2 first_velocity = sampleVelocity(first, -2.0f, 0.0f, view_projection);
    check(std::abs(first_velocity.x) < 0.01f && std::abs(first_velocity.y) < 0.01f,
          "首帧速度为 0");

    // 第二帧：立方体移到 +2，当前位置速度为正 x
    scene.getEntity(entity)->transform().position_ = {2.0f, 0.0f, 0.0f};
    const std::vector<std::byte> second = run_velocity();
    const glm::vec2 second_velocity = sampleVelocity(second, 2.0f, 0.0f, view_projection);
    const glm::vec2 old_position_velocity = sampleVelocity(second, -2.0f, 0.0f, view_projection);
    std::printf("[INFO] 速度：首帧 %.4f 移动后 %.4f 旧位置 %.4f\n", first_velocity.x,
                second_velocity.x, old_position_velocity.x);
    check(std::abs(second_velocity.x - 0.5083f) < 0.03f,
          "移动物体速度与可见面解析值一致");
    check(std::abs(second_velocity.y) < 0.05f, "速度 y 分量接近 0");
    check(std::abs(old_position_velocity.x) < 0.01f, "旧位置的背景速度为 0");

    // TAA 带速度纹理的 resolve 端到端（不崩溃且输出可见立方体）
    {
        gfx::TaaPass taa(*device, OW_SHADER_DIR, {128, 128},
                         rhi::RenderTargetFormat::Rgba16Float);
        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {128, 128};
        color_desc.format_ = rhi::RenderTargetFormat::Rgba16Float;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {128, 128};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        const auto render_frame = [&](glm::vec3 position, rhi::Texture* velocity) {
            scene.getEntity(entity)->transform().position_ = position;
            taa.beginFrame(camera);
            (void)device->beginFrame();
            renderer.renderVelocity(device->commandList(), *velocity_target, scene, camera);
            rhi::RenderTarget* targets[] = {color_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_depth_ = true;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), scene, camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {128, 128}, scene, camera);
            device->commandList().endPass();
            (void)taa.resolve(device->commandList(), *color_target, *depth_target, camera,
                              velocity);
            device->endFrame();
            device->waitIdle();
        };
        render_frame({-2.0f, 0.0f, 0.0f}, nullptr);
        render_frame({2.0f, 0.0f, 0.0f}, velocity_target.get());
        std::vector<std::byte> output;
        device->readTexture(taa.result(), output);
        // 采样立方体当前位置 (+2,0) 的像素
        const glm::mat4 vp = camera.projectionMatrix() * camera.viewMatrix();
        const glm::vec4 clip = vp * glm::vec4(2.0f, 0.0f, 0.0f, 1.0f);
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        const int px = static_cast<int>((ndc.x * 0.5f + 0.5f) * 128.0f);
        const int py = static_cast<int>((0.5f + ndc.y * 0.5f) * 128.0f);
        const std::size_t index =
            (static_cast<std::size_t>(py) * 128U + static_cast<std::size_t>(px)) * 8U;
        const std::uint16_t half_red = static_cast<std::uint16_t>(
            std::to_integer<unsigned>(output[index]) |
            (std::to_integer<unsigned>(output[index + 1U]) << 8U));
        std::printf("[INFO] TAA 速度 resolve 立方体像素 R=%.3f\n", halfToFloat(half_red));
        check(halfToFloat(half_red) > 0.05f, "TAA 速度 resolve 输出可见");
        check(device->validationErrorCount() == 0, "速度 pass + 场景 pass 无验证错误");
    }

    if (g_failures == 0) {
        std::printf("[OK] TAA 速度缓冲：首帧为 0、移动后非零\n");
        return 0;
    }
    return 1;
}
