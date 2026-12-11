// SDF 纹理化反射测试：体素层索引 + albedo 纹理数组，反射颜色从单色 albedo
// 切换为数组纹理。场景：金属球反射相机后方 SDF 盒子（盒子在 SDF 中且屏外）。
// 盒子单色 albedo 为绿色、层 1 对应纹理数组红色：有层纹理时球体反射红，
// 无层纹理时回退绿色。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/sdf.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

int channelAt(const std::vector<std::byte>& pixels, int x, int y, int component) {
    const std::size_t index =
        (static_cast<std::size_t>(y) * 64U + static_cast<std::size_t>(x)) * 4U +
        static_cast<std::size_t>(component);
    return std::to_integer<int>(pixels[index]);
}

struct CubeGeometry {
    std::vector<ow::gfx::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

CubeGeometry makeCube(const glm::vec3& center, float half) {
    CubeGeometry cube;
    for (int z = -1; z <= 1; z += 2) {
        for (int y = -1; y <= 1; y += 2) {
            for (int x = -1; x <= 1; x += 2) {
                ow::gfx::Vertex vertex;
                vertex.position_ =
                    center + glm::vec3(static_cast<float>(x) * half,
                                       static_cast<float>(y) * half,
                                       static_cast<float>(z) * half);
                vertex.normal_ = glm::vec3(0.0f, 1.0f, 0.0f);
                cube.vertices_.push_back(vertex);
            }
        }
    }
    // 顶点顺序索引：bit0=x、bit1=y、bit2=z
    const std::uint32_t faces[6][4] = {
        {0, 1, 3, 2}, {4, 6, 7, 5}, {0, 4, 5, 1},
        {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 5, 7, 3},
    };
    for (const auto& face : faces) {
        cube.indices_.insert(cube.indices_.end(),
                             {face[0], face[1], face[2], face[0], face[2], face[3]});
    }
    return cube;
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW SDF 纹理反射测试", 64, 64);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    // SDF 体素：盒子在相机后方 (0,0,8)，单色绿；层索引 1 → 数组层 0（红）
    CubeGeometry cube = makeCube({0.0f, 0.0f, 8.0f}, 1.0f);
    const gfx::SdfMeshInstance instance{
        cube.vertices_, cube.indices_, glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f),
        nullptr, 0, 1, glm::vec3(0.0f), 1};
    const glm::vec3 bounds_min{-20.0f, -20.0f, -20.0f};
    const glm::vec3 bounds_max{20.0f, 20.0f, 20.0f};
    const gfx::SdfVolume volume =
        gfx::buildSceneSdf(std::span<const gfx::SdfMeshInstance>(&instance, 1),
                           bounds_min, bounds_max, 64, 20.0f);
    check(!volume.layer_.empty(), "SDF 体积包含层索引");
    check(std::any_of(volume.layer_.begin(), volume.layer_.end(),
                      [](std::uint8_t layer) { return layer == 1U; }),
          "命中体素记录材质层 1");

    // SDF 距离/albedo 3D 纹理
    rhi::TextureDesc sdf_desc{};
    sdf_desc.size_ = {64, 64};
    sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
    sdf_desc.volume_ = true;
    sdf_desc.depth_ = 64;
    sdf_desc.generateMipmaps_ = false;
    sdf_desc.address_u_ = rhi::SamplerAddressMode::ClampToEdge;
    sdf_desc.address_v_ = rhi::SamplerAddressMode::ClampToEdge;
    sdf_desc.address_w_ = rhi::SamplerAddressMode::ClampToEdge;
    sdf_desc.pixels_ = std::as_bytes(std::span(volume.pixels_));
    auto sdf_texture = std::make_shared<gfx::Texture>(device->createTexture(sdf_desc));

    const std::shared_ptr<gfx::Texture> layer_texture =
        gfx::createSdfLayerTexture(*device, volume);
    check(layer_texture != nullptr, "层索引纹理创建");

    // albedo 数组：层 0 红、层 1 蓝（4x4）
    std::vector<std::byte> array_pixels(4U * 4U * 4U * 2U);
    for (std::size_t i = 0; i < 16U; ++i) {
        array_pixels[i * 4U] = std::byte{255};      // 层 0 红
        array_pixels[i * 4U + 3U] = std::byte{255};
        array_pixels[16U * 4U + i * 4U + 2U] = std::byte{255};  // 层 1 蓝
        array_pixels[16U * 4U + i * 4U + 3U] = std::byte{255};
    }
    rhi::TextureDesc array_desc{};
    array_desc.size_ = {4, 4};
    array_desc.format_ = rhi::TextureFormat::Rgba8Unorm;
    array_desc.pixels_ = array_pixels;
    array_desc.layers_ = 2;
    array_desc.generateMipmaps_ = false;
    array_desc.address_u_ = rhi::SamplerAddressMode::Repeat;
    array_desc.address_v_ = rhi::SamplerAddressMode::Repeat;
    auto albedo_array =
        std::make_shared<gfx::Texture>(device->createTexture(array_desc));

    // 金属球（反射 SDF 盒子）
    scene::Scene scene;
    const auto sphere_entity = scene.createEntity();
    scene.getEntity(sphere_entity)->transform().position_ = {0.0f, 0.0f, 0.0f};
    gfx::MeshComponent sphere_component;
    sphere_component.mesh_ = gfx::Mesh::createSphere(*device, 1.0f, 32, 16);
    auto sphere_material = std::make_shared<gfx::Material>();
    sphere_material->base_color_ = glm::vec3(1.0f);
    sphere_material->metallic_ = 1.0f;
    sphere_material->roughness_ = 0.02f;
    sphere_material->shading_ = gfx::ShadingModel::Pbr;
    sphere_component.material_ = sphere_material;
    scene.getEntity(sphere_entity)->add<gfx::MeshComponent>(std::move(sphere_component));

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 5.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    gfx::Renderer renderer(*device, OW_SHADER_DIR, rhi::RenderTargetFormat::Rgba8Unorm);
    renderer.setSceneSdf(sdf_texture, bounds_min, bounds_max);
    renderer.setAmbient({0.5f, 0.5f, 0.5f});
    renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);

    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {64, 64};
    color_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
    const auto color_target = device->createRenderTarget(color_desc);

    const auto render_frame = [&]() {
        device->beginFrame();
        rhi::RenderTarget* targets[] = {color_target.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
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

    renderer.setSdfReflectionTextures(layer_texture, albedo_array);
    const std::vector<std::byte> textured = render_frame();
    renderer.setSdfReflectionTextures(nullptr, nullptr);
    const std::vector<std::byte> plain = render_frame();

    const int textured_r = channelAt(textured, 32, 32, 0);
    const int textured_g = channelAt(textured, 32, 32, 1);
    const int plain_r = channelAt(plain, 32, 32, 0);
    const int plain_g = channelAt(plain, 32, 32, 1);
    std::printf("[INFO] 中心像素：纹理反射 R=%d G=%d；单色反射 R=%d G=%d\n", textured_r,
                textured_g, plain_r, plain_g);
    check(textured_r > textured_g + 30, "层纹理反射为红色（数组层 0）");
    check(plain_g > plain_r + 30, "无层纹理回退单色绿色 albedo");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] SDF 纹理化反射全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
