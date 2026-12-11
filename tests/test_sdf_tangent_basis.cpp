// SDF 反射切线基测试：同一 SDF 盒子与强 +y 斜率法线贴图，只改实例参考切线
// （+X 与 +Y），命中点法线扰动方向随之旋转，太阳朝下时反射亮度应明显不同。
// 另验证体积切线编码、层纹理回退（清空切线体积回到任意基，与 +X 输出一致）。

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
#include <cmath>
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

std::size_t differingPixels(const std::vector<std::byte>& left,
                            const std::vector<std::byte>& right) {
    std::size_t count = 0;
    for (std::size_t i = 0; i + 3 < left.size(); i += 4) {
        if (left[i] != right[i] || left[i + 1] != right[i + 1] ||
            left[i + 2] != right[i + 2]) {
            ++count;
        }
    }
    return count;
}

// 与 src/gfx/sdf.cpp 的 encodeTangentOct 相反的解码
glm::vec3 decodeTangentOct(std::uint8_t stored_x, std::uint8_t stored_y) {
    const glm::vec2 e((static_cast<float>(stored_x) - 128.0f) / 127.0f,
                      (static_cast<float>(stored_y) - 128.0f) / 127.0f);
    glm::vec3 n(e.x, e.y, 1.0f - std::abs(e.x) - std::abs(e.y));
    if (n.z < 0.0f) {
        const float x = n.x;
        const float y = n.y;
        n.x = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        n.y = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
    }
    return glm::normalize(n);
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
    gfx::Window window("OW SDF 切线基测试", 64, 64);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    // 同一盒子几何，两个实例只差参考切线：+X 与 +Y
    CubeGeometry cube = makeCube({0.0f, 0.0f, 8.0f}, 1.0f);
    const glm::vec3 bounds_min{-20.0f, -20.0f, -20.0f};
    const glm::vec3 bounds_max{20.0f, 20.0f, 20.0f};
    const auto buildVolume = [&](const glm::vec3& tangent) {
        gfx::SdfMeshInstance instance{
            cube.vertices_, cube.indices_, glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f),
            nullptr, 0, 1, glm::vec3(0.0f), 1};
        instance.tangent_ = tangent;
        return gfx::buildSceneSdf(std::span<const gfx::SdfMeshInstance>(&instance, 1),
                                  bounds_min, bounds_max, 64, 20.0f);
    };
    const gfx::SdfVolume volume_x = buildVolume({1.0f, 0.0f, 0.0f});
    gfx::SdfVolume volume_y = buildVolume({0.0f, 1.0f, 0.0f});

    check(volume_x.tangent_.size() == volume_x.layer_.size() * 2U,
          "体积包含逐体素切线编码");
    // 找一个材质层命中体素解码切线方向
    const auto sampleTangent = [](const gfx::SdfVolume& volume) {
        for (std::size_t i = 0; i < volume.layer_.size(); ++i) {
            if (volume.layer_[i] == 1U && volume.tangent_[i * 2U] != 0U) {
                return decodeTangentOct(volume.tangent_[i * 2U],
                                        volume.tangent_[i * 2U + 1U]);
            }
        }
        return glm::vec3(0.0f);
    };
    const glm::vec3 decoded_x = sampleTangent(volume_x);
    const glm::vec3 decoded_y = sampleTangent(volume_y);
    std::printf("[INFO] 解码切线：+X 体积 (%.2f %.2f %.2f)，+Y 体积 (%.2f %.2f %.2f)\n",
                decoded_x.x, decoded_x.y, decoded_x.z, decoded_y.x, decoded_y.y,
                decoded_y.z);
    check(glm::dot(decoded_x, glm::vec3(1.0f, 0.0f, 0.0f)) > 0.99f,
          "命中体素编码 +X 切线");
    check(glm::dot(decoded_y, glm::vec3(0.0f, 1.0f, 0.0f)) > 0.99f,
          "命中体素编码 +Y 切线");

    const auto makeSdfTexture = [&](const gfx::SdfVolume& volume) {
        rhi::TextureDesc desc{};
        desc.size_ = {64, 64};
        desc.format_ = rhi::TextureFormat::Rgba32Float;
        desc.volume_ = true;
        desc.depth_ = 64;
        desc.generateMipmaps_ = false;
        desc.address_u_ = rhi::SamplerAddressMode::ClampToEdge;
        desc.address_v_ = rhi::SamplerAddressMode::ClampToEdge;
        desc.address_w_ = rhi::SamplerAddressMode::ClampToEdge;
        desc.pixels_ = std::as_bytes(std::span(volume.pixels_));
        return std::make_shared<gfx::Texture>(device->createTexture(desc));
    };
    const auto sdf_texture_x = makeSdfTexture(volume_x);
    const auto sdf_texture_y = makeSdfTexture(volume_y);
    const auto layer_texture_x = gfx::createSdfLayerTexture(*device, volume_x);
    const auto layer_texture_y = gfx::createSdfLayerTexture(*device, volume_y);
    check(layer_texture_x != nullptr && layer_texture_y != nullptr, "层纹理创建");

    // 红色 albedo 数组与强 +y 斜率法线数组（layers=2 才会创建 2D_ARRAY 视图）
    std::vector<std::byte> albedo_pixels(4U * 4U * 4U * 2U);
    for (std::size_t i = 0; i < 32U; ++i) {
        albedo_pixels[i * 4U] = std::byte{255};
        albedo_pixels[i * 4U + 3U] = std::byte{255};
    }
    rhi::TextureDesc albedo_desc{};
    albedo_desc.size_ = {4, 4};
    albedo_desc.format_ = rhi::TextureFormat::Rgba8Unorm;
    albedo_desc.pixels_ = albedo_pixels;
    albedo_desc.layers_ = 2;
    albedo_desc.generateMipmaps_ = false;
    albedo_desc.address_u_ = rhi::SamplerAddressMode::Repeat;
    albedo_desc.address_v_ = rhi::SamplerAddressMode::Repeat;
    const auto albedo_array =
        std::make_shared<gfx::Texture>(device->createTexture(albedo_desc));

    std::vector<std::byte> normal_pixels(8U);
    for (std::size_t layer = 0; layer < 2U; ++layer) {
        normal_pixels[layer * 4U] = std::byte{128};
        normal_pixels[layer * 4U + 1U] = std::byte{255};  // 切线空间 +y 斜率
        normal_pixels[layer * 4U + 2U] = std::byte{255};
        normal_pixels[layer * 4U + 3U] = std::byte{255};
    }
    rhi::TextureDesc normal_desc{};
    normal_desc.size_ = {1, 1};
    normal_desc.format_ = rhi::TextureFormat::Rgba8Unorm;
    normal_desc.pixels_ = normal_pixels;
    normal_desc.layers_ = 2;
    normal_desc.generateMipmaps_ = false;
    const auto normal_array =
        std::make_shared<gfx::Texture>(device->createTexture(normal_desc));

    scene::Scene scene;
    const auto sphere_entity = scene.createEntity();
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
    renderer.setAmbient({0.3f, 0.3f, 0.3f});
    // 盒子前表面命中法线朝 +Z；切线 +X 时 bitangent = -Y，+y 斜率扰动朝下，
    // 太阳朝下时 ndotl 增大。切线 +Y 时 bitangent = +X，扰动水平，ndotl = 0。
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

    renderer.setSceneSdf(sdf_texture_x, bounds_min, bounds_max);
    renderer.setSdfReflectionTextures(layer_texture_x, albedo_array, normal_array);
    const std::vector<std::byte> along_x = render_frame();
    renderer.setSceneSdf(sdf_texture_y, bounds_min, bounds_max);
    renderer.setSdfReflectionTextures(layer_texture_y, albedo_array, normal_array);
    const std::vector<std::byte> along_y = render_frame();

    const int x_brightness = channelAt(along_x, 32, 32, 0) +
                             channelAt(along_x, 32, 32, 1) +
                             channelAt(along_x, 32, 32, 2);
    const int y_brightness = channelAt(along_y, 32, 32, 0) +
                             channelAt(along_y, 32, 32, 1) +
                             channelAt(along_y, 32, 32, 2);
    std::printf("[INFO] 中心像素亮度：切线 +X=%d，切线 +Y=%d\n", x_brightness,
                y_brightness);
    check(std::abs(x_brightness - y_brightness) > 30,
          "参考切线方向改变反射亮度");

    // 清空切线数组 → 层纹理回退任意基（等价旧行为 +X），应与 +X 输出一致
    gfx::SdfVolume volume_fallback = volume_y;
    volume_fallback.tangent_.clear();
    const auto fallback_layer = gfx::createSdfLayerTexture(*device, volume_fallback);
    check(fallback_layer != nullptr, "无切线体积层纹理创建");
    renderer.setSceneSdf(sdf_texture_y, bounds_min, bounds_max);
    renderer.setSdfReflectionTextures(fallback_layer, albedo_array, normal_array);
    const std::vector<std::byte> fallback = render_frame();
    const std::size_t fallback_diff = differingPixels(along_x, fallback);
    std::printf("[INFO] 回退像素差：%zu\n", fallback_diff);
    check(fallback_diff == 0, "无切线体积回退任意基（与 +X 一致）");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] SDF 反射切线基全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
