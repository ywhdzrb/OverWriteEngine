// 世界 GI 未初始化体素补光测试：屏外物体（相机背后）不进入屏幕 GI，
// gi_world_fill 用 SDF 反照率 × 环境色填充其体素；空白体素填充黑色。
// 读回 Rgba32Float 3D 世界 GI 纹理检查 A 标记与颜色。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/gi_pass.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/sdf.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过世界 GI 补光测试\n");
        return 0;
    }

    gfx::Platform platform;
    gfx::Window window("OW 世界 GI 补光测试", 64, 64);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    // 世界 GI 默认范围与 SDF 体积一致：[-64,-8,-64] 尺寸 [128,64,128]
    const glm::vec3 bounds_min{-64.0f, -8.0f, -64.0f};
    const glm::vec3 bounds_size{128.0f, 64.0f, 128.0f};
    constexpr std::uint32_t kSdfResolution = 96;
    CubeGeometry cube = makeCube({0.0f, 0.0f, -15.0f}, 1.0f);
    const gfx::SdfMeshInstance instance{
        cube.vertices_, cube.indices_, glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f),
        nullptr, 0, 1, glm::vec3(0.0f), 0};
    const gfx::SdfVolume volume =
        gfx::buildSceneSdf(std::span<const gfx::SdfMeshInstance>(&instance, 1),
                           bounds_min, bounds_min + bounds_size, kSdfResolution,
                           20.0f);

    rhi::TextureDesc sdf_desc{};
    sdf_desc.size_ = {kSdfResolution, kSdfResolution};
    sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
    sdf_desc.volume_ = true;
    sdf_desc.depth_ = kSdfResolution;
    sdf_desc.generateMipmaps_ = false;
    sdf_desc.address_u_ = rhi::SamplerAddressMode::ClampToEdge;
    sdf_desc.address_v_ = rhi::SamplerAddressMode::ClampToEdge;
    sdf_desc.address_w_ = rhi::SamplerAddressMode::ClampToEdge;
    sdf_desc.pixels_ = std::as_bytes(std::span(volume.pixels_));
    auto sdf_texture = std::make_shared<gfx::Texture>(device->createTexture(sdf_desc));

    // 深度全背景（场景没有屏幕内几何）
    rhi::RenderTargetDesc depth_desc{};
    depth_desc.size_ = {64, 64};
    depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
    const auto depth_target = device->createRenderTarget(depth_desc);

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 100.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 5.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});
    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();

    gfx::GiPass gi(*device, OW_SHADER_DIR, {64, 64});
    device->beginFrame();
    {
        rhi::CommandList& commands = device->commandList();
        // 先清空深度（全背景；无颜色附件）
        rhi::RenderPassDesc depth_pass{};
        depth_pass.depth_target_ = depth_target.get();
        depth_pass.clear_depth_ = true;
        commands.beginPass(depth_pass);
        commands.endPass();
        gi.render(commands, *depth_target, sdf_texture->rhiTexture(), bounds_min,
                  bounds_size, view_projection, camera.position());
    }
    // 渲染帧内的 frameSlot 对应的世界 GI 纹理；endFrame 后槽位可能前进
    const std::shared_ptr<gfx::Texture> world_gi_texture = gi.worldGiTexture();
    device->endFrame();
    device->waitIdle();

    const std::uint32_t resolution = gi.worldGiResolution();
    std::vector<std::byte> pixels;
    device->readTexture(world_gi_texture->rhiTexture(), pixels);
    check(pixels.size() == static_cast<std::size_t>(resolution) * resolution *
                               resolution * 16U,
          "世界 GI 纹理读回长度");
    const auto voxelAt = [&](std::uint32_t x, std::uint32_t y, std::uint32_t z) {
        const std::size_t index =
            ((static_cast<std::size_t>(z) * resolution + y) * resolution + x) * 4U;
        float values[4]{};
        std::memcpy(values, pixels.data() + static_cast<std::size_t>(index) * 4U,
                    sizeof(values));
        return glm::vec4(values[0], values[1], values[2], values[3]);
    };
    // 盒子在 (0,0,-15) → 体素 x=32、y=(0+8)/64*64=8、z=(-15+64)/128*64≈24.5
    bool found_box = false;
    bool found_fill_color = false;
    for (std::uint32_t z = 23; z <= 25; ++z) {
        for (std::uint32_t y = 7; y <= 9; ++y) {
            for (std::uint32_t x = 31; x <= 33; ++x) {
                const glm::vec4 voxel = voxelAt(x, y, z);
                if (voxel.w >= 0.5f) {
                    found_box = true;
                    if (voxel.x > 0.05f && voxel.x > voxel.y && voxel.x > voxel.z) {
                        found_fill_color = true;
                    }
                }
            }
        }
    }
    check(found_box, "屏外物体体素被标记已初始化");
    check(found_fill_color, "屏外物体体素用红色反照率补光");
    // 空白区域也标记为已初始化但颜色接近 0
    const glm::vec4 empty = voxelAt(8, 20, 8);
    check(empty.w >= 0.5f && empty.x < 0.02f && empty.y < 0.02f && empty.z < 0.02f,
          "空白体素填充黑色");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] 世界 GI 补光全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
