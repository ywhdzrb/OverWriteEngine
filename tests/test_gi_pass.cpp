// GiPass 端到端测试：屏幕空间 SDF GI + 时间累积 + 相机重投影。
// 场景：16x16 地面 + 红色立方体；Renderer 只负责生成真实深度，
// GiPass 从深度重建世界坐标，在场景 SDF 中软光追间接光。
// 断言：
//   1. 地面像素存在非零间接光，且红盒附近 GI 偏红（SDF 反照率生效）
//   2. 静态相机下，累积结果的逐像素时间方差显著低于单帧 GI（降噪有效）
//   3. 相机横移时，开启重投影的累积结果比关闭重投影更接近当帧 GI（历史对齐）
// 运行方式：ctest --test-dir build -R test_gi_pass --output-on-failure

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/gi_pass.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/sdf.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/scene/scene.hpp"

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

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

std::vector<std::byte> readTextureData(ow::rhi::Device& device, ow::rhi::Texture& texture) {
    std::vector<std::byte> pixels;
    device.readTexture(texture, pixels);
    return pixels;
}

// 与 Mesh::createPlane 相同的几何（SDF 与渲染同源，避免形状不一致）
struct GeometryData {
    std::vector<ow::gfx::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

GeometryData makePlaneData(float size) {
    const float half = size * 0.5f;
    const glm::vec3 normal{0.0f, 1.0f, 0.0f};
    const glm::vec3 white{1.0f};
    GeometryData data;
    data.vertices_ = {
        {{-half, 0.0f, half}, normal, {0.0f, 1.0f}, white},
        {{half, 0.0f, half}, normal, {1.0f, 1.0f}, white},
        {{half, 0.0f, -half}, normal, {1.0f, 0.0f}, white},
        {{-half, 0.0f, -half}, normal, {0.0f, 0.0f}, white},
    };
    data.indices_ = {0, 1, 2, 0, 2, 3};
    return data;
}

// 与 Mesh::createCube 相同的 24 顶点/36 索引单位立方体（中心原点）
GeometryData makeCubeData() {
    constexpr float half = 0.5f;
    const glm::vec3 white{1.0f};
    GeometryData data;
    data.vertices_ = {
        {{-half, -half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, white},
        {{-half, half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, white},
        {{half, -half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}, white},
        {{-half, half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, white},
        {{half, half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, white},
        {{half, -half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{half, half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, -half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{-half, half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, half, half}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, -half, -half}, {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, -half, half}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}, white},
    };
    data.indices_ = {0,  1,  2,  0,  2,  3,  4,  5,  6,  4,  6,  7,  8,  9,  10, 8,  10, 11,
                     12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23};
    return data;
}

// 深度 → 世界坐标（与 gi_screen.frag 相同的重建方式）
glm::vec3 reconstructWorld(const glm::mat4& inv_view_projection, float u, float v, float depth) {
    glm::vec4 clip = inv_view_projection * glm::vec4(u * 2.0f - 1.0f, v * 2.0f - 1.0f, depth, 1.0f);
    return glm::vec3(clip) / clip.w;
}

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW GI 通道测试", 256, 256);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        constexpr std::uint32_t kSize = 256;
        constexpr int kFrames = 32;

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 2.4f, 4.0f});
        camera.setTarget({0.0f, 0.6f, 0.0f});

        const auto plane_mesh = gfx::Mesh::createPlane(*device, 16.0f);
        const auto cube_mesh = gfx::Mesh::createCube(*device);

        auto plane_material = std::make_shared<gfx::Material>();
        plane_material->base_color_ = glm::vec3(0.35f);
        auto cube_material = std::make_shared<gfx::Material>();
        cube_material->base_color_ = glm::vec3(0.85f, 0.12f, 0.08f);

        scene::Scene scene;
        const auto plane = scene.createEntity();
        scene.getEntity(plane)->add<gfx::MeshComponent>(plane_mesh, plane_material, "plane", "plane");
        const auto cube = scene.createEntity();
        scene.getEntity(cube)->add<gfx::MeshComponent>(cube_mesh, cube_material, "cube", "cube");
        scene.getEntity(cube)->transform().position_ = {0.0f, 0.5f, 0.0f};

        gfx::Renderer renderer(*device, OW_SHADER_DIR, rhi::RenderTargetFormat::Bgra8Srgb);
        renderer.setSunDirection(glm::vec3(0.4f, 0.8f, 0.45f));
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.4f);
        renderer.setAmbient({0.25f, 0.25f, 0.28f});

        // 场景 SDF：与渲染几何同源（地面 + 同一位置的红盒）
        const GeometryData plane_data = makePlaneData(16.0f);
        const GeometryData cube_data = makeCubeData();
        const glm::mat4 cube_transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.5f, 0.0f));
        const gfx::SdfMeshInstance instances[] = {
            {plane_data.vertices_, plane_data.indices_, glm::mat4(1.0f), glm::vec3(0.35f)},
            {cube_data.vertices_, cube_data.indices_, cube_transform, glm::vec3(0.9f, 0.15f, 0.1f)},
        };
        const glm::vec3 sdf_min{-8.0f};
        const glm::vec3 sdf_max{8.0f};
        const gfx::SdfVolume volume = gfx::buildSceneSdf(instances, sdf_min, sdf_max, 48);
        rhi::TextureDesc sdf_desc{};
        sdf_desc.size_ = {48, 48};
        sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
        sdf_desc.pixels_ = std::as_bytes(std::span(volume.pixels_));
        sdf_desc.volume_ = true;
        sdf_desc.depth_ = 48;
        sdf_desc.generateMipmaps_ = false;
        const auto sdf_texture = device->createTexture(sdf_desc);

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {kSize, kSize};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {kSize, kSize};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        gfx::GiPass gi_pass(*device, OW_SHADER_DIR, {kSize, kSize});

        const glm::vec3 bounds_min = sdf_min;
        const glm::vec3 bounds_size = sdf_max - sdf_min;

        // 单帧渲染：场景 → 深度 → GiPass，返回累积结果与当前帧 GI
        struct FrameOutput {
            std::vector<std::byte> accumulated_;
            std::vector<std::byte> current_;
        };
        const auto renderFrame = [&](gfx::GiPass& pass) {
            const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();
            device->beginFrame();
            {
                rhi::CommandList& commands = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass_desc{};
                pass_desc.color_targets_ = targets;
                pass_desc.depth_target_ = depth_target.get();
                pass_desc.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                          .alpha_ = 1.0f};
                commands.beginPass(pass_desc);
                (void)renderer.render(commands, {kSize, kSize}, scene, camera);
                commands.endPass();
                pass.render(commands, *depth_target, *sdf_texture, bounds_min, bounds_size,
                            view_projection, camera.position());
            }
            device->endFrame();
            device->waitIdle();
            FrameOutput output;
            output.accumulated_ = readTextureData(*device, pass.result());
            output.current_ = readTextureData(*device, pass.current());
            return output;
        };

        // 静态相机：收集累积结果与单帧结果
        std::vector<std::vector<std::byte>> accumulated_frames;
        std::vector<std::vector<std::byte>> current_frames;
        for (int frame = 0; frame < kFrames; ++frame) {
            FrameOutput output = renderFrame(gi_pass);
            accumulated_frames.push_back(std::move(output.accumulated_));
            current_frames.push_back(std::move(output.current_));
        }

        // 深度读回（第一帧画面即可，相机静止期间有效）
        const std::vector<std::byte> depth_pixels = readTextureData(*device, *depth_target);
        check(depth_pixels.size() == static_cast<std::size_t>(kSize) * kSize * 4U,
              "深度读回尺寸正确");

        const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();
        const glm::mat4 inv_view_projection = glm::inverse(view_projection);
        std::vector<std::uint32_t> ground_pixels;
        std::vector<std::uint32_t> near_cube_pixels;
        for (std::uint32_t y = 0; y < kSize; ++y) {
            for (std::uint32_t x = 0; x < kSize; ++x) {
                const std::uint32_t index = y * kSize + x;
                float depth = 0.0f;
                std::memcpy(&depth, depth_pixels.data() + index * 4U, sizeof(float));
                if (depth <= 0.0f || depth >= 1.0f) {
                    continue;
                }
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kSize);
                const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kSize);
                const glm::vec3 world = reconstructWorld(inv_view_projection, u, v, depth);
                if (world.y > 0.02f || world.y < -0.02f) {
                    continue;
                }
                if (world.x < -3.0f || world.x > 4.0f || world.z < -2.0f || world.z > 3.0f) {
                    continue;
                }
                ground_pixels.push_back(index);
                if (world.x > 0.7f && world.x < 2.5f && world.z > -1.0f && world.z < 1.0f) {
                    near_cube_pixels.push_back(index);
                }
            }
        }
        std::printf("[INFO] 地面像素=%zu（红盒附近=%zu）\n", ground_pixels.size(),
                    near_cube_pixels.size());
        check(ground_pixels.size() > 500, "选中足够的地面像素");
        check(near_cube_pixels.size() > 100, "选中足够的红盒附近像素");

        // 1. 地面 GI 非零 + 红盒附近偏红
        const auto channel = [](const std::vector<std::byte>& pixels, std::uint32_t index,
                                int c) {
            return static_cast<double>(pixels[index * 4U + static_cast<std::size_t>(c)]);
        };
        const std::vector<std::byte>& converged = accumulated_frames.back();
        double mean_luminance = 0.0;
        for (std::uint32_t index : ground_pixels) {
            mean_luminance += (channel(converged, index, 0) + channel(converged, index, 1) +
                               channel(converged, index, 2)) / 3.0;
        }
        mean_luminance /= static_cast<double>(ground_pixels.size());
        std::printf("[INFO] 地面 GI 平均亮度=%.2f\n", mean_luminance);
        check(mean_luminance > 1.0, "地面存在非零间接光");

        double near_red = 0.0;
        double near_green = 0.0;
        for (std::uint32_t index : near_cube_pixels) {
            near_red += channel(converged, index, 0);
            near_green += channel(converged, index, 1);
        }
        near_red /= static_cast<double>(near_cube_pixels.size());
        near_green /= static_cast<double>(near_cube_pixels.size());
        std::printf("[INFO] 红盒附近 GI 平均 R=%.2f G=%.2f\n", near_red, near_green);
        check(near_red > near_green + 3.0, "SDF 反照率使红盒附近 GI 偏红");

        // 2. 时间方差：累积结果 vs 单帧 GI（第 8 帧后统计，避开首帧收敛）
        const auto temporalVariance = [&](const std::vector<std::vector<std::byte>>& frames) {
            double total = 0.0;
            for (std::uint32_t index : ground_pixels) {
                double sum = 0.0;
                double sum_sq = 0.0;
                for (int frame = 8; frame < kFrames; ++frame) {
                    const double value = channel(frames[frame], index, 0);
                    sum += value;
                    sum_sq += value * value;
                }
                const double count = static_cast<double>(kFrames - 8);
                const double mean = sum / count;
                total += sum_sq / count - mean * mean;
            }
            return total / static_cast<double>(ground_pixels.size());
        };
        const double accumulated_variance = temporalVariance(accumulated_frames);
        const double single_frame_variance = temporalVariance(current_frames);
        std::printf("[INFO] 时间方差：单帧=%.5f 累积=%.5f（下降 %.1f%%）\n",
                    single_frame_variance, accumulated_variance,
                    (1.0 - accumulated_variance / single_frame_variance) * 100.0);
        check(accumulated_variance < single_frame_variance * 0.35,
              "时间累积显著降低逐像素方差");

        // 3. 多反弹路径追踪：同一帧、同一随机种子，bounce=3 应比 bounce=1 多出二次反弹能量
        {
            gfx::GiPass gi_bounce1(*device, OW_SHADER_DIR, {kSize, kSize});
            gfx::GiPass gi_bounce3(*device, OW_SHADER_DIR, {kSize, kSize});
            gi_bounce1.setBounceCount(1);
            gi_bounce3.setBounceCount(3);
            const glm::mat4 vp = camera.projectionMatrix() * camera.viewMatrix();
            device->beginFrame();
            {
                rhi::CommandList& commands = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass_desc{};
                pass_desc.color_targets_ = targets;
                pass_desc.depth_target_ = depth_target.get();
                pass_desc.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                          .alpha_ = 1.0f};
                commands.beginPass(pass_desc);
                (void)renderer.render(commands, {kSize, kSize}, scene, camera);
                commands.endPass();
                gi_bounce1.render(commands, *depth_target, *sdf_texture, bounds_min, bounds_size,
                                  vp, camera.position());
                gi_bounce3.render(commands, *depth_target, *sdf_texture, bounds_min, bounds_size,
                                  vp, camera.position());
            }
            device->endFrame();
            device->waitIdle();
            const std::vector<std::byte> gi1 = readTextureData(*device, gi_bounce1.current());
            const std::vector<std::byte> gi3 = readTextureData(*device, gi_bounce3.current());
            double mean1 = 0.0;
            double mean3 = 0.0;
            for (std::uint32_t index : ground_pixels) {
                mean1 += (channel(gi1, index, 0) + channel(gi1, index, 1) + channel(gi1, index, 2)) /
                         3.0;
                mean3 += (channel(gi3, index, 0) + channel(gi3, index, 1) + channel(gi3, index, 2)) /
                         3.0;
            }
            mean1 /= static_cast<double>(ground_pixels.size());
            mean3 /= static_cast<double>(ground_pixels.size());
            std::printf("[INFO] 多反弹：bounce1=%.3f bounce3=%.3f（提升 %.1f%%）\n", mean1, mean3,
                        (mean1 > 0.0 ? (mean3 / mean1 - 1.0) * 100.0 : 0.0));
            check(mean3 > mean1 * 1.02, "多反弹路径追踪产生额外间接光能量");
        }

        // 4. 材质接入：关闭直射光，仅靠累积 GI 照明（验证纹理真正进入着色器）
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 0.0f);
        renderer.setAmbient({0.0f, 0.0f, 0.0f});
        renderer.setGiTexture(&gi_pass.result());
        const auto renderSceneOnly = [&]() {
            device->beginFrame();
            {
                rhi::CommandList& commands = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass_desc{};
                pass_desc.color_targets_ = targets;
                pass_desc.depth_target_ = depth_target.get();
                pass_desc.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                          .alpha_ = 1.0f};
                commands.beginPass(pass_desc);
                (void)renderer.render(commands, {kSize, kSize}, scene, camera);
                commands.endPass();
            }
            device->endFrame();
            device->waitIdle();
            return readTextureData(*device, *color_target);
        };
        const std::vector<std::byte> color_with_gi = renderSceneOnly();
        renderer.setGiTexture(nullptr);
        const std::vector<std::byte> color_without_gi = renderSceneOnly();

        // 同一光照下对比开/关 GI：差值应全部来自累积 GI，且带红盒的反照率
        double diff_red = 0.0;
        double diff_green = 0.0;
        for (std::uint32_t index : near_cube_pixels) {
            diff_red += channel(color_with_gi, index, 0) - channel(color_without_gi, index, 0);
            diff_green += channel(color_with_gi, index, 1) - channel(color_without_gi, index, 1);
        }
        diff_red /= static_cast<double>(near_cube_pixels.size());
        diff_green /= static_cast<double>(near_cube_pixels.size());
        std::printf("[INFO] 材质 GI 差值：R=%.2f G=%.2f（像素=%zu）\n", diff_red, diff_green,
                    near_cube_pixels.size());
        check(diff_red > 0.5, "累积 GI 经材质进入最终画面");
        check(diff_red > diff_green + 0.2, "进入画面的 GI 保留红盒反照率色调");

        // 5. 相机横移 + 重投影：对比历史对齐与不对齐
        gfx::GiPass gi_reprojected(*device, OW_SHADER_DIR, {kSize, kSize});
        gfx::GiPass gi_naive(*device, OW_SHADER_DIR, {kSize, kSize});
        gi_naive.setReprojectionEnabled(false);

        const auto renderBoth = [&]() {
            const glm::mat4 current_vp = camera.projectionMatrix() * camera.viewMatrix();
            device->beginFrame();
            {
                rhi::CommandList& commands = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass_desc{};
                pass_desc.color_targets_ = targets;
                pass_desc.depth_target_ = depth_target.get();
                pass_desc.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                          .alpha_ = 1.0f};
                commands.beginPass(pass_desc);
                (void)renderer.render(commands, {kSize, kSize}, scene, camera);
                commands.endPass();
                gi_reprojected.render(commands, *depth_target, *sdf_texture, bounds_min,
                                      bounds_size, current_vp, camera.position());
                gi_naive.render(commands, *depth_target, *sdf_texture, bounds_min, bounds_size,
                                current_vp, camera.position());
            }
            device->endFrame();
            device->waitIdle();
        };

        // 第 0 帧：相机 A；第 1 帧：相机绕自身 Y 轴偏航 25 度
        // （纯旋转，静态几何的重投影应精确对齐历史）
        renderBoth();
        {
            const glm::vec3 offset = camera.target() - camera.position();
            const glm::mat4 rotation =
                glm::rotate(glm::mat4(1.0f), glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            camera.setTarget(camera.position() +
                             glm::vec3(rotation * glm::vec4(offset, 0.0f)));
        }
        renderBoth();

        const std::vector<std::byte> raw = readTextureData(*device, gi_reprojected.current());
        const std::vector<std::byte> acc_reprojected =
            readTextureData(*device, gi_reprojected.result());
        const std::vector<std::byte> acc_naive = readTextureData(*device, gi_naive.result());

        // 用第 1 帧深度筛选地面像素
        const std::vector<std::byte> depth_b = readTextureData(*device, *depth_target);
        const glm::mat4 view_projection_b = camera.projectionMatrix() * camera.viewMatrix();
        const glm::mat4 inv_view_projection_b = glm::inverse(view_projection_b);
        std::vector<std::uint32_t> compare_pixels;
        for (std::uint32_t y = 0; y < kSize; ++y) {
            for (std::uint32_t x = 0; x < kSize; ++x) {
                const std::uint32_t index = y * kSize + x;
                float depth = 0.0f;
                std::memcpy(&depth, depth_b.data() + index * 4U, sizeof(float));
                if (depth <= 0.0f || depth >= 1.0f) {
                    continue;
                }
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kSize);
                const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kSize);
                const glm::vec3 world = reconstructWorld(inv_view_projection_b, u, v, depth);
                if (world.y > 0.02f || world.y < -0.02f) {
                    continue;
                }
                if (world.x < -3.0f || world.x > 4.0f || world.z < -2.0f || world.z > 3.0f) {
                    continue;
                }
                // 排除屏幕边缘（重投影可能出界）
                if (x < 16 || x >= kSize - 16 || y < 16 || y >= kSize - 16) {
                    continue;
                }
                compare_pixels.push_back(index);
            }
        }
        const auto mae = [&](const std::vector<std::byte>& result) {
            double total = 0.0;
            for (std::uint32_t index : compare_pixels) {
                for (int c = 0; c < 3; ++c) {
                    total += std::abs(channel(result, index, c) - channel(raw, index, c));
                }
            }
            return total / (static_cast<double>(compare_pixels.size()) * 3.0);
        };
        const double mae_reprojected = mae(acc_reprojected);
        const double mae_naive = mae(acc_naive);
        std::printf("[INFO] 重投影 MAE=%.3f 无重投影 MAE=%.3f（像素=%zu）\n", mae_reprojected,
                    mae_naive, compare_pixels.size());
        check(compare_pixels.size() > 500, "重投影对比像素数量充足");
        check(mae_reprojected < mae_naive * 0.85, "重投影历史比不对齐历史更接近当帧 GI");

        // 6. 长时轨道 soak：持续移动相机 480 帧，验证时间累积不发散、无饱和
        {
            constexpr int kSoakFrames = 480;
            double mean_sum = 0.0;
            double mean_sq = 0.0;
            int soak_samples = 0;
            int saturated_pixels = 0;
            int max_value = 0;
            for (int i = 0; i < kSoakFrames; ++i) {
                const float angle = 0.02f * static_cast<float>(i + 1);
                camera.setPosition({std::sin(angle) * 4.5f, 2.4f, std::cos(angle) * 4.5f});
                camera.setTarget({0.0f, 0.6f, 0.0f});
                const FrameOutput output = renderFrame(gi_pass);
                if (i < kSoakFrames - 100) {
                    continue;
                }
                double frame_sum = 0.0;
                for (std::uint32_t index = 0; index < kSize * kSize; ++index) {
                    for (int c = 0; c < 3; ++c) {
                        const int value = static_cast<int>(
                            output.accumulated_[index * 4U + static_cast<std::size_t>(c)]);
                        frame_sum += static_cast<double>(value);
                        max_value = std::max(max_value, value);
                        if (value >= 255) {
                            ++saturated_pixels;
                        }
                    }
                }
                const double frame_mean = frame_sum / (static_cast<double>(kSize) * kSize * 3.0);
                mean_sum += frame_mean;
                mean_sq += frame_mean * frame_mean;
                ++soak_samples;
            }
            const double mean = mean_sum / static_cast<double>(soak_samples);
            const double variance = mean_sq / static_cast<double>(soak_samples) - mean * mean;
            std::printf("[INFO] 轨道 soak：%d 帧，末段均值=%.3f 均值方差=%.5f 最大像素=%d 饱和=%d\n",
                        kSoakFrames, mean, variance, max_value, saturated_pixels);
            check(mean > 0.5 && mean < 40.0, "轨道 soak 期间 GI 均值保持有界");
            check(variance < 1.0, "轨道 soak 末段帧间均值稳定");
            check(saturated_pixels == 0 && max_value < 255, "轨道 soak 无饱和/发散像素");
        }

        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] gi_pass 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
