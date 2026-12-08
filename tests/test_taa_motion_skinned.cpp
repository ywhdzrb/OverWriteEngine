// TAA 蒙皮速度测试：SkinnedMeshComponent 移动时 renderVelocity 写出非零速度与
// 覆盖掩码；透明蒙皮不写速度。离屏读回 Rgba16Float 解码断言。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/skinned_mesh.hpp>
#include <ow/gfx/skinned_model.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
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

struct VelocitySample {
    float x_ = 0.0f;
    float y_ = 0.0f;
    float alpha_ = 0.0f;
};

VelocitySample sampleVelocity(const std::vector<std::byte>& pixels, float world_x,
                              float world_y, const glm::mat4& view_projection) {
    const glm::vec4 clip = view_projection * glm::vec4(world_x, world_y, 0.0f, 1.0f);
    if (clip.w == 0.0f) {
        return {};
    }
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    const int x = static_cast<int>((ndc.x * 0.5f + 0.5f) * 128.0f);
    const int y = static_cast<int>((0.5f + ndc.y * 0.5f) * 128.0f);
    if (x < 0 || y < 0 || x >= 128 || y >= 128) {
        return {};
    }
    const std::size_t index =
        (static_cast<std::size_t>(y) * 128U + static_cast<std::size_t>(x)) * 8U;
    std::uint16_t values[4]{};
    std::memcpy(values, pixels.data() + index, sizeof(values));
    return {halfToFloat(values[0]), halfToFloat(values[1]), halfToFloat(values[3])};
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW TAA 蒙皮速度测试", 128, 128);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    const gfx::SkeletalModel model = gfx::loadSkeletalModel(
        std::string(OW_ASSET_DIR) + "/models/skinned_texture_quad.gltf");
    if (model.parts_.empty()) {
        std::printf("[FAIL] 蒙皮模型没有网格块\n");
        return 1;
    }
    const auto shared_model = std::make_shared<gfx::SkeletalModel>(model);
    const auto mesh = gfx::SkinnedMesh::create(*device, model.parts_[0]);
    auto material = std::make_shared<gfx::Material>();
    material->base_color_ = glm::vec3(1.0f);

    scene::Scene scene;
    const auto entity = scene.createEntity();
    gfx::SkinnedMeshComponent component;
    component.mesh_ = mesh;
    component.model_ = shared_model;
    component.material_ = material;
    scene.getEntity(entity)->add<gfx::SkinnedMeshComponent>(std::move(component));

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 10.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    gfx::Renderer renderer(*device, OW_SHADER_DIR);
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

    // 帧 1：实体在原点，速度 0、覆盖掩码 1
    const std::vector<std::byte> first = run_velocity();
    const VelocitySample first_center = sampleVelocity(first, 0.0f, 0.0f, view_projection);
    check(std::abs(first_center.x_) < 0.01f, "蒙皮首帧速度为 0");
    check(first_center.alpha_ > 0.5f, "蒙皮像素覆盖掩码为 1");

    // 帧 2：实体移到 x=2，速度为正 x
    scene.getEntity(entity)->transform().position_ = {2.0f, 0.0f, 0.0f};
    const std::vector<std::byte> second = run_velocity();
    const VelocitySample moved = sampleVelocity(second, 2.0f, 0.0f, view_projection);
    const VelocitySample old_position = sampleVelocity(second, 0.0f, 0.0f, view_projection);
    std::printf("[INFO] 蒙皮速度：首帧 %.4f 移动后 %.4f 掩码 %.1f 旧位置掩码 %.1f\n",
                first_center.x_, moved.x_, moved.alpha_, old_position.alpha_);
    check(moved.x_ > 0.1f, "蒙皮移动速度为正 x");
    check(moved.alpha_ > 0.5f, "移动后蒙皮覆盖掩码为 1");
    check(old_position.alpha_ < 0.1f, "旧位置无蒙皮覆盖");

    // 透明蒙皮：不写速度（掩码 0）
    material->alpha_ = 0.5f;
    scene.getEntity(entity)->transform().position_ = {0.0f, 0.0f, 0.0f};
    const std::vector<std::byte> transparent = run_velocity();
    const VelocitySample transparent_center =
        sampleVelocity(transparent, 0.0f, 0.0f, view_projection);
    check(transparent_center.alpha_ < 0.1f, "透明蒙皮不写速度");

    // 隐藏实体不写速度
    material->alpha_ = 1.0f;
    scene.getEntity(entity)->setVisible(false);
    const std::vector<std::byte> hidden = run_velocity();
    check(sampleVelocity(hidden, 0.0f, 0.0f, view_projection).alpha_ < 0.1f,
          "隐藏蒙皮不写速度");
    scene.getEntity(entity)->setVisible(true);
    check(device->validationErrorCount() == 0, "蒙皮速度无验证错误");

    if (g_failures == 0) {
        std::printf("[OK] TAA 蒙皮速度：覆盖掩码与运动矢量\n");
        return 0;
    }
    return 1;
}
