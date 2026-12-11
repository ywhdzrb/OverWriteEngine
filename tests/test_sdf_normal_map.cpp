// SDF 反射法线贴图测试：同一 SDF 盒子与红色 albedo 数组，比较平坦法线
// （128,128,255）与强切线法线（128,255,128）下的反射亮度；法线扰动改变
// 命中点 ndotl，中心像素亮度应明显不同。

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

    // albedo 数组：两层 4x4 红色
    std::vector<std::byte> array_pixels(4U * 4U * 4U * 2U);
    for (std::size_t i = 0; i < 16U * 2U; ++i) {
        array_pixels[i * 4U] = std::byte{255};
        array_pixels[i * 4U + 3U] = std::byte{255};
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

    // 法线数组：平坦（128,128,255）与强切线斜率（128,255,128），各 2 层
    const auto makeNormalArray = [&](std::uint8_t g) {
        std::vector<std::byte> pixels(1U * 1U * 4U * 2U);
        for (std::size_t i = 0; i < 2U; ++i) {
            pixels[i * 4U] = std::byte{128};
            pixels[i * 4U + 1U] = static_cast<std::byte>(g);
            pixels[i * 4U + 2U] = std::byte{255};
            pixels[i * 4U + 3U] = std::byte{255};
        }
        rhi::TextureDesc desc{};
        desc.size_ = {1, 1};
        desc.format_ = rhi::TextureFormat::Rgba8Unorm;
        desc.pixels_ = pixels;
        desc.layers_ = 2;
        desc.generateMipmaps_ = false;
        return std::make_shared<gfx::Texture>(device->createTexture(desc));
    };
    const auto flat_normal_array = makeNormalArray(128);
    const auto strong_normal_array = makeNormalArray(255);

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
    renderer.setAmbient({0.3f, 0.3f, 0.3f});
    // 命中前表面法线朝 +Z，强法线扰动沿 -Y（bitangent）；太阳朝下时 ndotl 增大
    renderer.setSunDirection({0.0f, -1.0f, 0.0f});
    renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.0f);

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

    renderer.setSdfReflectionTextures(layer_texture, albedo_array,
                                      flat_normal_array);
    const std::vector<std::byte> flat = render_frame();
    renderer.setSdfReflectionTextures(layer_texture, albedo_array,
                                      strong_normal_array);
    const std::vector<std::byte> strong = render_frame();

    const int flat_brightness = channelAt(flat, 32, 32, 0) +
                                 channelAt(flat, 32, 32, 1) +
                                 channelAt(flat, 32, 32, 2);
    const int strong_brightness = channelAt(strong, 32, 32, 0) +
                                   channelAt(strong, 32, 32, 1) +
                                   channelAt(strong, 32, 32, 2);
    std::printf("[INFO] 中心像素亮度：平坦=%d，强法线=%d\n", flat_brightness,
                strong_brightness);
    check(std::abs(flat_brightness - strong_brightness) > 30,
          "法线贴图扰动改变反射亮度");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] SDF 反射法线贴图全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
