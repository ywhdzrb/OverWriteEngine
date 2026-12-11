// GPU 草测试：实例化交叉草叶渲染、风摆帧差异、空实例 no-op。
// 离屏 64x64，读回绿色像素计数。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/grass.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <array>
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

std::size_t greenPixels(const std::vector<std::byte>& pixels) {
    std::size_t count = 0;
    for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
        const int r = std::to_integer<int>(pixels[i]);
        const int g = std::to_integer<int>(pixels[i + 1]);
        const int b = std::to_integer<int>(pixels[i + 2]);
        if (g > r + 10 && g > b + 10) {
            ++count;
        }
    }
    return count;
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

} // namespace

int main() {
    using namespace ow;

    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过 GPU 草测试\n");
        return 0;
    }

    gfx::Platform platform;
    gfx::Window window("OW GPU 草测试", 64, 64);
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
    camera.setPerspective(45.0f, 0.1f, 100.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 2.0f, 8.0f});
    camera.setTarget({0.0f, 0.5f, 0.0f});

    std::vector<gfx::VegetationPlacement> placements;
    for (int i = 0; i < 60; ++i) {
        const float x = -2.5f + static_cast<float>(i % 10) * 0.55f;
        const float z = -1.0f + static_cast<float>(i / 10) * 0.5f;
        gfx::VegetationPlacement placement;
        placement.position_ = {x, 0.0f, z};
        placement.yaw_ = static_cast<float>(i) * 0.7f;
        placement.scale_ = 1.0f;
        placements.push_back(placement);
    }

    gfx::GpuGrass grass(*device, OW_SHADER_DIR, rhi::RenderTargetFormat::Rgba8Unorm, 1);
    grass.setPlacements(placements);
    check(grass.instanceCount() == placements.size(), "实例数量与撒点一致");

    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {64, 64};
    color_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
    const auto color_target = device->createRenderTarget(color_desc);

    const auto render_frame = [&](float time_seconds) {
        device->beginFrame();
        rhi::RenderTarget* targets[] = {color_target.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        rhi::CommandList& commands = device->commandList();
        commands.beginPass(pass);
        grass.draw(commands, camera, time_seconds);
        commands.endPass();
        device->endFrame();
        device->waitIdle();
        std::vector<std::byte> pixels;
        device->readTexture(*color_target, pixels);
        return pixels;
    };

    const std::vector<std::byte> first = render_frame(0.0f);
    check(grass.lastDrawCalls() == 1, "单次实例化 draw");
    const std::size_t green = greenPixels(first);
    std::printf("[INFO] 绿色像素：%zu\n", green);
    check(green > 100, "草叶渲染出现绿色像素");

    const std::vector<std::byte> wind = render_frame(1.5f);
    const std::size_t changed = differingPixels(first, wind);
    std::printf("[INFO] 风摆帧差异像素：%zu\n", changed);
    check(changed > 20, "风摆改变草叶位置");

    // 草叶贴图/impostor：8x8 纹理中间两列不透明，alpha cutout 裁掉两侧
    std::vector<std::byte> grass_pixels(8U * 8U * 4U, std::byte{0});
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const std::size_t index = (static_cast<std::size_t>(y) * 8U + x) * 4U;
            const bool blade = x >= 3 && x <= 4;
            grass_pixels[index] = std::byte{blade ? 255 : 0};
            grass_pixels[index + 1] = std::byte{blade ? 255 : 0};
            grass_pixels[index + 2] = std::byte{blade ? 255 : 0};
            grass_pixels[index + 3] = std::byte{blade ? 255 : 0};
        }
    }
    const std::shared_ptr<gfx::Texture> grass_texture = gfx::Texture::create(
        *device, std::span<const std::byte>(grass_pixels), 8, 8, false, 1.0f,
        rhi::TextureFormat::Rgba8Unorm);
    grass.setTexture(grass_texture.get());
    const std::vector<std::byte> shaped = render_frame(0.0f);
    std::printf("[INFO] 草叶纹理：%zu -> %zu 绿色像素\n", greenPixels(first),
                greenPixels(shaped));
    check(greenPixels(shaped) < greenPixels(first) * 3 / 4, "alpha cutout 裁掉草叶两侧");
    check(differingPixels(first, shaped) > 0, "草叶纹理改变渲染");
    grass.setTexture(nullptr);

    // 远处草（相机前方 20m 以上）+ 视距剔除
    std::vector<gfx::VegetationPlacement> distant = placements;
    for (int i = 0; i < 40; ++i) {
        gfx::VegetationPlacement placement;
        placement.position_ = {-3.0f + static_cast<float>(i % 8) * 0.8f, 0.0f,
                               -8.0f - static_cast<float>(i / 8) * 1.5f};
        placement.yaw_ = static_cast<float>(i) * 0.5f;
        placement.scale_ = 3.0f;  // 远处草放大，单面/交叉面的覆盖差异明显
        distant.push_back(placement);
    }
    grass.setPlacements(distant);
    const std::vector<std::byte> unculled = render_frame(0.0f);
    const std::size_t unculled_green = greenPixels(unculled);
    grass.setCulling(12.0f, 4.0f, 0.15f);
    const std::vector<std::byte> culled = render_frame(0.0f);
    const std::size_t culled_green = greenPixels(culled);
    std::printf("[INFO] 视距剔除：%zu -> %zu 绿色像素\n", unculled_green,
                culled_green);
    check(unculled_green > culled_green + 100, "视距剔除减少远处草叶");
    check(culled_green > 0, "近处草叶保留");
    grass.setCulling(0.0f);
    const std::vector<std::byte> restored = render_frame(0.0f);
    check(greenPixels(restored) == unculled_green, "关闭剔除恢复全部草叶");

    // 草叶 LOD：近处不受影响，远处只画单面（覆盖减少）
    grass.setPlacements(placements);
    const std::vector<std::byte> near_full = render_frame(0.0f);
    grass.setLeafLod(10.0f);
    const std::vector<std::byte> near_lod = render_frame(0.0f);
    check(differingPixels(near_full, near_lod) == 0, "近处草叶不受 LOD 影响");

    grass.setPlacements(distant);
    grass.setLeafLod(0.0f);
    const std::vector<std::byte> far_full = render_frame(0.0f);
    grass.setLeafLod(10.0f);
    const std::vector<std::byte> far_lod = render_frame(0.0f);
    std::printf("[INFO] 草叶 LOD：%zu -> %zu 绿色像素，差异 %zu\n",
                greenPixels(far_full), greenPixels(far_lod),
                differingPixels(far_full, far_lod));
    // 交叉草叶的两片投影大量重叠，单面化主要减少边缘覆盖；断言不增加且确实变化
    check(greenPixels(far_lod) <= greenPixels(far_full),
          "远处草叶 LOD 不增加覆盖");
    check(differingPixels(far_full, far_lod) > 0, "远处草叶 LOD 改变渲染");
    grass.setLeafLod(0.0f);

    // 独立低模网格：远处草整体换成单三角卡片，近处仍是主网格
    const std::array<gfx::GrassVertex, 3> low_vertices{{
        {{-0.5f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}},
        {{0.5f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}},
        {{0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.5f, 0.0f}},
    }};
    const std::array<std::uint32_t, 3> low_indices{{0, 1, 2}};
    grass.setPlacements(placements);
    grass.setLowMesh(low_vertices, low_indices);
    grass.setLowDistance(100.0f);  // 近处全部走主网格
    const std::vector<std::byte> near_lowmesh = render_frame(0.0f);
    check(differingPixels(near_full, near_lowmesh) == 0,
          "低模阈值之外主网格渲染不变");
    check(grass.lastDrawCalls() == 2, "低模网格增加一次 draw");

    grass.setPlacements(distant);
    grass.setLowDistance(5.0f);  // 距离约 14m > 5，远处全部切低模
    const std::vector<std::byte> far_lowmesh = render_frame(0.0f);
    std::printf("[INFO] 低模卡片：%zu -> %zu 绿色像素，差异 %zu\n",
                greenPixels(far_full), greenPixels(far_lowmesh),
                differingPixels(far_full, far_lowmesh));
    check(differingPixels(far_full, far_lowmesh) > 0, "远处草换成低模网格");
    check(greenPixels(far_lowmesh) < greenPixels(far_full), "低模卡片覆盖更少");
    grass.setLeafLod(10.0f);
    const std::vector<std::byte> far_lowmesh_lod = render_frame(0.0f);
    check(differingPixels(far_lowmesh, far_lowmesh_lod) == 0,
          "低模网格不应用单面 LOD");
    grass.setLeafLod(0.0f);
    grass.setLowDistance(0.0f);
    grass.setLowMesh({}, {});
    const std::vector<std::byte> far_no_low = render_frame(0.0f);
    check(differingPixels(far_full, far_no_low) == 0, "清除低模网格恢复主网格");
    check(grass.lastDrawCalls() == 1, "无低模网格时单次 draw");

    grass.clear();
    const std::vector<std::byte> empty = render_frame(0.0f);
    check(greenPixels(empty) == 0 && grass.lastDrawCalls() == 0,
          "空实例不绘制");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] GPU 草全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
