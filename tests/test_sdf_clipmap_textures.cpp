// SDF clipmap 纹理自动上传测试：绑定 Device 后，applyCompleted 生成体积
// 纹理与材质层索引纹理；读回体积纹理与 CPU 体积一致，相机移动重建后同步更新。

#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/sdf_clipmap.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/task.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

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

} // namespace

int main() {
    using namespace ow;

    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过 SDF clipmap 纹理测试\n");
        return 0;
    }

    gfx::Platform platform;
    gfx::Window window("OW SDF clipmap 纹理测试", 64, 64);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    scene::Scene scene;
    const auto box_entity = scene.createEntity();
    scene.getEntity(box_entity)->transform().position_ = {0.0f, 0.0f, 0.0f};
    gfx::MeshComponent component;
    component.mesh_ = gfx::Mesh::createCube(*device);
    auto material = std::make_shared<gfx::Material>();
    material->base_color_ = {1.0f, 0.5f, 0.25f};
    component.material_ = material;
    scene.getEntity(box_entity)->add<gfx::MeshComponent>(std::move(component));

    TaskScheduler scheduler;
    gfx::SceneSdfClipmap clipmap(scheduler, {.resolution_ = 32, .extent_ = 32.0f});
    clipmap.setDevice(device.get());
    check(clipmap.volumeTexture() == nullptr, "绑定 Device 前无纹理");

    clipmap.update({0.0f, 0.0f, 0.0f}, scene);
    clipmap.wait();
    check(clipmap.hasVolume(), "clipmap 已构建体积");
    const std::shared_ptr<gfx::Texture> volume_texture = clipmap.volumeTexture();
    const std::shared_ptr<gfx::Texture> layer_texture = clipmap.layerTexture();
    check(volume_texture != nullptr, "体积纹理自动创建");
    check(layer_texture != nullptr, "层索引纹理自动创建");
    check(volume_texture->size().width_ == 32 && layer_texture->size().width_ == 32,
          "纹理分辨率与体积一致");

    std::vector<std::byte> pixels;
    device->readTexture(volume_texture->rhiTexture(), pixels);
    const gfx::SdfVolume& volume = clipmap.volume();
    check(pixels.size() == volume.pixels_.size() * sizeof(float),
          "体积纹理读回长度");
    check(std::memcmp(pixels.data(), volume.pixels_.data(), pixels.size()) == 0,
          "体积纹理内容与 CPU 体积一致");

    // 相机移动超过重建阈值：新体积与新纹理同步
    clipmap.update({12.0f, 0.0f, 0.0f}, scene);
    clipmap.wait();
    check(clipmap.hasVolume(), "相机移动后重建完成");
    check(clipmap.volumeTexture() != nullptr && clipmap.layerTexture() != nullptr,
          "重建后纹理仍可用");
    check(clipmap.volumeTexture()->size().width_ ==
              clipmap.volume().resolution_,
          "新体积纹理分辨率一致");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] SDF clipmap 纹理全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
