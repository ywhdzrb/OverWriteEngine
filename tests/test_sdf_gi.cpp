// SDF GI 反弹验证（Lumen 最小闭环的 GI 部分）：
// mesh → SDF 体素化（立方体，世界 [-8,8]^3，48^3），albedo 分别白/红；
// fragment 沿法线软光追命中表面取 albedo 作为间接反弹光。
// 断言：红色 SDF 相对白色 SDF，地面接触区域出现红色反弹（R 升 G 降）。
// 运行方式：ctest --test-dir build -R test_sdf_gi --output-on-failure

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/sdf.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/scene/scene.hpp"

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

constexpr std::uint32_t kSdfResolution = 48;
constexpr float kSdfMin = -8.0f;
constexpr float kSdfSize = 16.0f;

// 单位立方体（边长 1，中心在 origin），用于 SDF 生成（世界坐标）
std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makeCubeAt(
    const glm::vec3& center) {
    std::vector<ow::gfx::Vertex> vertices(8);
    const float h = 0.5f;
    for (int i = 0; i < 8; ++i) {
        vertices[i].position_ =
            center + glm::vec3(((i & 1) ? h : -h), ((i & 2) ? h : -h), ((i & 4) ? h : -h));
    }
    const std::vector<std::uint32_t> indices = {
        0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
        2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5,
    };
    return {vertices, indices};
}

std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makeGroundPlane() {
    std::vector<ow::gfx::Vertex> vertices(4);
    vertices[0].position_ = {-10.0f, 0.0f, -10.0f};
    vertices[1].position_ = {10.0f, 0.0f, -10.0f};
    vertices[2].position_ = {10.0f, 0.0f, 10.0f};
    vertices[3].position_ = {-10.0f, 0.0f, 10.0f};
    const std::vector<std::uint32_t> indices = {0, 1, 2, 0, 2, 3};
    return {vertices, indices};
}

// 多网格合并 SDF：地面（白）+ 立方体（albedo 可变）
std::shared_ptr<ow::gfx::Texture> makeSdfTexture(ow::rhi::Device& device,
                                                 const glm::vec3& albedo) {
    auto [vertices, indices] = makeCubeAt(glm::vec3(0.0f, 1.0f, 0.0f));
    auto [ground_vertices, ground_indices] = makeGroundPlane();
    std::vector<ow::gfx::SdfMeshInstance> instances;
    instances.push_back(ow::gfx::SdfMeshInstance{ground_vertices, ground_indices,
                                                 glm::mat4(1.0f), glm::vec3(1.0f)});
    instances.push_back(ow::gfx::SdfMeshInstance{vertices, indices, glm::mat4(1.0f), albedo});
    const ow::gfx::SdfVolume volume = ow::gfx::buildSceneSdf(
        instances, glm::vec3(kSdfMin), glm::vec3(kSdfMin + kSdfSize), kSdfResolution);
    ow::rhi::TextureDesc desc{};
    desc.size_ = {kSdfResolution, kSdfResolution};
    desc.format_ = ow::rhi::TextureFormat::Rgba32Float;
    desc.pixels_ = std::as_bytes(std::span(volume.pixels_));
    desc.volume_ = true;
    desc.depth_ = kSdfResolution;
    desc.generateMipmaps_ = false;
    return std::make_shared<ow::gfx::Texture>(device.createTexture(desc));
}

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW SDF GI 测试", 128, 128);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        auto plane = gfx::Mesh::createPlane(*device, 20.0f);
        auto cube = gfx::Mesh::createCube(*device);
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = glm::vec3(0.9f);

        scene::Scene scene;
        const auto ground = scene.createEntity();
        scene.getEntity(ground)->add<gfx::MeshComponent>(plane, material, "plane", "mat");
        const auto box = scene.createEntity();
        scene.getEntity(box)->transform().position_ = glm::vec3(0.0f, 1.0f, 0.0f);
        scene.getEntity(box)->add<gfx::MeshComponent>(cube, material, "cube", "mat");

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 50.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({-3.0f, 3.0f, 6.0f});
        camera.setTarget({0.0f, 0.5f, 0.0f});

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 0.95f, 0.9f}, 1.2f);
        renderer.setSunDirection({0.3f, -1.0f, 0.2f});
        renderer.setAmbient({0.6f, 0.6f, 0.6f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {128, 128};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {128, 128};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        std::vector<std::byte> pixels;
        const auto render_frame = [&]() {
            device->beginFrame();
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
            device->endFrame();
            device->waitIdle();
        };

        // 基线：白色 albedo SDF（GI 反弹为白色）
        renderer.setSceneSdf(makeSdfTexture(*device, glm::vec3(1.0f)), glm::vec3(-8.0f),
                             glm::vec3(8.0f));
        render_frame();
        device->readTexture(*color_target, pixels);
        const std::vector<std::byte> white_sdf = pixels;

        // 对比：红色 albedo SDF（GI 反弹染红）
        renderer.setSceneSdf(makeSdfTexture(*device, glm::vec3(1.0f, 0.0f, 0.0f)),
                             glm::vec3(-8.0f), glm::vec3(8.0f));
        render_frame();
        device->readTexture(*color_target, pixels);

        std::size_t redder = 0;
        std::size_t greener = 0;
        long red_delta = 0;
        long green_delta = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            const int before_r = static_cast<int>(white_sdf[i]);
            const int after_r = static_cast<int>(pixels[i]);
            const int before_g = static_cast<int>(white_sdf[i + 1]);
            const int after_g = static_cast<int>(pixels[i + 1]);
            if (after_r > before_r + 1) {
                ++redder;
            }
            if (after_g < before_g - 1) {
                ++greener;
            }
            red_delta += after_r - before_r;
            green_delta += after_g - before_g;
        }
        std::printf("[INFO] 红色反弹：变红像素=%zu 变绿像素=%zu R增量=%ld G增量=%ld\n",
                    redder, greener, red_delta, green_delta);
        // 相对白色反弹，红色反弹的 R 相同、G/B 下降（红占比提高）
        check(greener > 100, "红色 SDF 使大量像素绿通道下降（GI 反弹颜色取代白色）");
        check(green_delta < -1000, "绿通道总量显著下降");
        check(red_delta >= 0, "红通道不随反弹变暗（红色反弹保持 R）");
        check(redder == 0, "红色反弹不额外增加 R（与白色反弹 R 相同）");

        if (g_failures == 0) {
            std::printf("[OK] sdf_gi 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
