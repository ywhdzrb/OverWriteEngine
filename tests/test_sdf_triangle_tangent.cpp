// SDF 逐三角形切线测试：同一竖直平面几何、同一实例（参考切线保持默认 +X），
// 只改顶点 UV 参数化方向（切线 +X 与 +Y）。命中点切线应来自三角形 UV 推导，
// 因此星形法线贴图的扰动方向随 UV 旋转，反射亮度明显不同。
// 另验证体积编码分别对应两个切线方向。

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

// 立方体（中心 (0,0,8)，半 1，24 顶点逐面 UV）
struct PlaneGeometry {
    std::vector<ow::gfx::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

// rotated_uv = true 时前表面 U 方向沿 +Y（切线 +Y）；否则 U 沿 +X（切线 +X）。
// 用厚盒子而不是零厚度平面：射线步进可能跨过单层平面，命中点落到背面，
// 梯度法线翻号会掩盖切线方向的作用。
PlaneGeometry makeBox(bool rotated_uv) {
    PlaneGeometry box;
    const glm::vec3 corners[6][4] = {
        {{-1.0f, -1.0f, 7.0f}, {1.0f, -1.0f, 7.0f}, {1.0f, 1.0f, 7.0f}, {-1.0f, 1.0f, 7.0f}},
        {{-1.0f, -1.0f, 9.0f}, {1.0f, -1.0f, 9.0f}, {1.0f, 1.0f, 9.0f}, {-1.0f, 1.0f, 9.0f}},
        {{-1.0f, -1.0f, 7.0f}, {-1.0f, -1.0f, 9.0f}, {-1.0f, 1.0f, 9.0f}, {-1.0f, 1.0f, 7.0f}},
        {{1.0f, -1.0f, 7.0f}, {1.0f, -1.0f, 9.0f}, {1.0f, 1.0f, 9.0f}, {1.0f, 1.0f, 7.0f}},
        {{-1.0f, 1.0f, 7.0f}, {1.0f, 1.0f, 7.0f}, {1.0f, 1.0f, 9.0f}, {-1.0f, 1.0f, 9.0f}},
        {{-1.0f, -1.0f, 7.0f}, {1.0f, -1.0f, 7.0f}, {1.0f, -1.0f, 9.0f}, {-1.0f, -1.0f, 9.0f}},
    };
    const glm::vec2 uv_standard[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
    const glm::vec2 uv_rotated[4] = {{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}};
    static constexpr glm::vec3 kNormals[6] = {
        {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f, 1.0f}, {-1.0f, 0.0f, 0.0f},
        {1.0f, 0.0f, 0.0f},  {0.0f, 1.0f, 0.0f}, {0.0f, -1.0f, 0.0f}};
    for (int face = 0; face < 6; ++face) {
        const std::uint32_t base = static_cast<std::uint32_t>(box.vertices_.size());
        for (int i = 0; i < 4; ++i) {
            ow::gfx::Vertex vertex;
            vertex.position_ = corners[face][i];
            vertex.normal_ = kNormals[face];
            // 只有前表面（face 0）承担反射命中，切换它的 UV 参数化
            vertex.uv_ = (face == 0 && rotated_uv) ? uv_rotated[i] : uv_standard[i];
            box.vertices_.push_back(vertex);
        }
        box.indices_.insert(box.indices_.end(), {base, base + 1, base + 2,
                                                 base, base + 2, base + 3});
    }
    return box;
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW SDF 逐三角形切线测试", 64, 64);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    const glm::vec3 bounds_min{-20.0f, -20.0f, -20.0f};
    const glm::vec3 bounds_max{20.0f, 20.0f, 20.0f};
    const auto buildVolume = [&](const PlaneGeometry& plane) {
        gfx::SdfMeshInstance instance{
            plane.vertices_, plane.indices_, glm::mat4(1.0f),
            glm::vec3(0.0f, 1.0f, 0.0f), nullptr, 0, 1, glm::vec3(0.0f), 1};
        // 参考切线保持默认 +X：若逐三角形切线未生效，两个体积的切线编码
        // 都应解码为 +X
        return gfx::buildSceneSdf(std::span<const gfx::SdfMeshInstance>(&instance, 1),
                                  bounds_min, bounds_max, 64, 20.0f);
    };
    const gfx::SdfVolume volume_x = buildVolume(makeBox(false));
    const gfx::SdfVolume volume_y = buildVolume(makeBox(true));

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
    std::printf("[INFO] 解码切线：UV 标准 (%.2f %.2f %.2f)，UV 旋转 (%.2f %.2f %.2f)\n",
                decoded_x.x, decoded_x.y, decoded_x.z, decoded_y.x, decoded_y.y,
                decoded_y.z);
    check(glm::dot(decoded_x, glm::vec3(1.0f, 0.0f, 0.0f)) > 0.99f,
          "UV 标准平面的体素切线为 +X（逐三角形推导）");
    check(glm::dot(decoded_y, glm::vec3(0.0f, 1.0f, 0.0f)) > 0.99f,
          "UV 旋转平面的体素切线为 +Y（实例切线仍为 +X）");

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

    std::vector<std::byte> albedo_pixels(4U * 4U * 4U * 2U);
    for (std::size_t i = 0; i < albedo_pixels.size() / 4U; ++i) {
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
    // 平面命中法线 -Z：切线 +X 时 bitangent = -Y，+y 斜率扰动朝下，
    // 太阳朝下时 ndotl 增大；切线 +Y 时 bitangent = +X，扰动水平，ndotl = 0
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
    std::printf("[INFO] 中心像素亮度：UV 标准(切线 +X)=%d，UV 旋转(切线 +Y)=%d\n",
                x_brightness, y_brightness);
    check(std::abs(x_brightness - y_brightness) > 30,
          "逐三角形切线改变反射亮度");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] SDF 逐三角形切线全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
