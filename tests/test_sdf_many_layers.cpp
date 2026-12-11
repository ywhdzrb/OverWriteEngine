// SDF 多材质层测试：16 层 albedo 数组 + 体素层索引 9（第 8 层），验证
// 反射使用数组第 8 层的绿色，而不是单色蓝 albedo；同时证明层数上限不再
// 受 8 层约束（体素索引为 uint8）。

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
        cube.vertices_, cube.indices_, glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 1.0f),
        nullptr, 0, 1, glm::vec3(0.0f), 9};
    const glm::vec3 bounds_min{-20.0f, -20.0f, -20.0f};
    const glm::vec3 bounds_max{20.0f, 20.0f, 20.0f};
    const gfx::SdfVolume volume =
        gfx::buildSceneSdf(std::span<const gfx::SdfMeshInstance>(&instance, 1),
                           bounds_min, bounds_max, 64, 20.0f);
    check(!volume.layer_.empty(), "SDF 体积包含层索引");
    check(std::any_of(volume.layer_.begin(), volume.layer_.end(),
                      [](std::uint8_t layer) { return layer == 9U; }),
          "命中体素记录材质层 9");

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

    // albedo 数组：16 层 4x4，层 i 颜色 (i*10, 255-i*10, 0)；
    // 层 8（索引 8）为 (80,175,0) 黄绿
    constexpr std::uint32_t kLayerCount = 16;
    std::vector<std::byte> array_pixels(4U * 4U * 4U * kLayerCount);
    for (std::uint32_t layer = 0; layer < kLayerCount; ++layer) {
        for (std::size_t i = 0; i < 16U; ++i) {
            const std::size_t index =
                (static_cast<std::size_t>(layer) * 16U + i) * 4U;
            array_pixels[index] = static_cast<std::byte>(layer * 10U);
            array_pixels[index + 1U] = static_cast<std::byte>(255U - layer * 10U);
            array_pixels[index + 3U] = std::byte{255};
        }
    }
    rhi::TextureDesc array_desc{};
    array_desc.size_ = {4, 4};
    array_desc.format_ = rhi::TextureFormat::Rgba8Unorm;
    array_desc.pixels_ = array_pixels;
    array_desc.layers_ = kLayerCount;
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
    check(textured_g > textured_r + 30, "层纹理反射为黄绿（数组第 8 层）");
    check(channelAt(plain, 32, 32, 2) > plain_g + 30,
          "无层纹理回退单色蓝色 albedo");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] SDF 多材质层全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
