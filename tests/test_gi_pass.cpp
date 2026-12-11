// GiPass 端到端测试：屏幕空间 SDF GI + 时间累积 + 相机重投影。
// 场景：16x16 地面 + 红色立方体；Renderer 只负责生成真实深度，
// GiPass 从深度重建世界坐标，在场景 SDF 中软光追间接光。
// 断言：
//   1. 地面像素存在非零间接光，且红盒附近 GI 偏红（SDF 反照率生效）
//   2. 静态相机下，累积结果的逐像素时间方差显著低于单帧 GI（降噪有效）
//   3. 相机横移时，开启重投影的累积结果比关闭重投影更接近当帧 GI（历史对齐）
// 运行方式：ctest --test-dir build -R test_gi_pass --output-on-failure

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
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
#include "ow/gfx/texture.hpp"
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

// IEEE 754 binary16 → float（Rgba16Float 读回）
float halfToFloat(std::uint16_t half) {
    const std::uint32_t sign = (half >> 15U) & 1U;
    const std::uint32_t exponent = (half >> 10U) & 0x1FU;
    const std::uint32_t mantissa = half & 0x3FFU;
    float value = 0.0f;
    if (exponent == 0U) {
        value = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 31U) {
        value = mantissa == 0U ? std::numeric_limits<float>::infinity()
                               : std::numeric_limits<float>::quiet_NaN();
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400U),
                           static_cast<int>(exponent) - 25);
    }
    return sign != 0U ? -value : value;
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
                renderer.prepareClusterCulling(commands, scene, camera);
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
        // 场景颜色目标仍是 8 位；GI 累积目标是 Rgba16Float
        const auto channel = [](const std::vector<std::byte>& pixels, std::uint32_t index,
                                int c) {
            return static_cast<double>(pixels[index * 4U + static_cast<std::size_t>(c)]);
        };
        const auto giChannel = [](const std::vector<std::byte>& pixels, std::uint32_t index,
                                  int c) {
            std::uint16_t raw = 0;
            std::memcpy(&raw,
                        pixels.data() + static_cast<std::size_t>(index) * 8U +
                            static_cast<std::size_t>(c) * 2U,
                        sizeof(raw));
            return static_cast<double>(halfToFloat(raw)) * 255.0;  // 与旧 8 位阈值可比
        };
        const std::vector<std::byte>& converged = accumulated_frames.back();
        double mean_luminance = 0.0;
        for (std::uint32_t index : ground_pixels) {
            mean_luminance += (giChannel(converged, index, 0) + giChannel(converged, index, 1) +
                               giChannel(converged, index, 2)) / 3.0;
        }
        mean_luminance /= static_cast<double>(ground_pixels.size());
        std::printf("[INFO] 地面 GI 平均亮度=%.2f\n", mean_luminance);
        check(mean_luminance > 1.0, "地面存在非零间接光");

        double near_red = 0.0;
        double near_green = 0.0;
        for (std::uint32_t index : near_cube_pixels) {
            near_red += giChannel(converged, index, 0);
            near_green += giChannel(converged, index, 1);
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
                    const double value = giChannel(frames[frame], index, 0);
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
                renderer.prepareClusterCulling(commands, scene, camera);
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
                mean1 += (giChannel(gi1, index, 0) + giChannel(gi1, index, 1) + giChannel(gi1, index, 2)) /
                         3.0;
                mean3 += (giChannel(gi3, index, 0) + giChannel(gi3, index, 1) + giChannel(gi3, index, 2)) /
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
                renderer.prepareClusterCulling(commands, scene, camera);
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

        // 8. SDF 距离钳制对 GI/AO 的影响（同一帧，钳制 2m vs 未钳制）
        {
            const gfx::SdfVolume volume_clamped =
                gfx::buildSceneSdf(instances, sdf_min, sdf_max, 48, 2.0f);
            const std::size_t corner = 0;  // 远角体素应被钳制
            std::printf("[INFO] 钳制对比：远角距离 %.2f -> %.2f\n",
                        volume.pixels_[corner * 4U], volume_clamped.pixels_[corner * 4U]);
            check(volume_clamped.pixels_[corner * 4U] < volume.pixels_[corner * 4U],
                  "距离钳制确实改变远景体素");

            rhi::TextureDesc clamp_desc{};
            clamp_desc.size_ = {48, 48};
            clamp_desc.format_ = rhi::TextureFormat::Rgba32Float;
            clamp_desc.volume_ = true;
            clamp_desc.depth_ = 48;
            clamp_desc.generateMipmaps_ = false;
            const auto make_sdf_texture = [&](const gfx::SdfVolume& source) {
                clamp_desc.pixels_ = std::as_bytes(std::span(source.pixels_));
                return std::make_shared<gfx::Texture>(device->createTexture(clamp_desc));
            };
            const auto tex_diag = make_sdf_texture(volume);
            const auto tex_clamped = make_sdf_texture(volume_clamped);

            gfx::GiPass clamp_diag_gi(*device, OW_SHADER_DIR, {kSize, kSize});
            gfx::GiPass clamp_clamped_gi(*device, OW_SHADER_DIR, {kSize, kSize});
            const glm::mat4 vp = camera.projectionMatrix() * camera.viewMatrix();
            device->beginFrame();
            {
                rhi::CommandList& cmd = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                renderer.prepareClusterCulling(cmd, scene, camera);
                cmd.beginPass(pass);
                (void)renderer.render(cmd, {kSize, kSize}, scene, camera);
                cmd.endPass();
                clamp_diag_gi.render(cmd, *depth_target, tex_diag->rhiTexture(), sdf_min,
                                     sdf_max - sdf_min, vp, camera.position());
                clamp_clamped_gi.render(cmd, *depth_target, tex_clamped->rhiTexture(), sdf_min,
                                        sdf_max - sdf_min, vp, camera.position());
            }
            device->endFrame();
            device->waitIdle();
            const std::vector<std::byte> gi_diag =
                readTextureData(*device, clamp_diag_gi.current());
            const std::vector<std::byte> gi_clamped_pixels =
                readTextureData(*device, clamp_clamped_gi.current());
            double gi_error = 0.0;
            for (const std::uint32_t index : near_cube_pixels) {
                gi_error += std::abs(giChannel(gi_diag, index, 0) -
                                     giChannel(gi_clamped_pixels, index, 0));
            }
            gi_error /= static_cast<double>(near_cube_pixels.size());

            const auto render_ao = [&](const std::shared_ptr<gfx::Texture>& texture) {
                renderer.setSceneSdf(texture, sdf_min, sdf_max);
                device->beginFrame();
                {
                    rhi::CommandList& cmd = device->commandList();
                    rhi::RenderTarget* targets[] = {color_target.get()};
                    rhi::RenderPassDesc pass{};
                    pass.color_targets_ = targets;
                    pass.depth_target_ = depth_target.get();
                    renderer.prepareClusterCulling(cmd, scene, camera);
                    cmd.beginPass(pass);
                    (void)renderer.render(cmd, {kSize, kSize}, scene, camera);
                    cmd.endPass();
                }
                device->endFrame();
                device->waitIdle();
                return readTextureData(*device, *color_target);
            };
            const std::vector<std::byte> ao_diag = render_ao(tex_diag);
            const std::vector<std::byte> ao_clamped = render_ao(tex_clamped);
            double ao_error = 0.0;
            for (const std::uint32_t index : near_cube_pixels) {
                ao_error += std::abs(channel(ao_diag, index, 0) - channel(ao_clamped, index, 0)) +
                            std::abs(channel(ao_diag, index, 1) - channel(ao_clamped, index, 1)) +
                            std::abs(channel(ao_diag, index, 2) - channel(ao_clamped, index, 2));
            }
            ao_error /= static_cast<double>(near_cube_pixels.size()) * 3.0;
            renderer.clearSceneSdf();
            std::printf("[INFO] SDF 钳制 2m：GI 平均误差 %.3f/255，AO 平均误差 %.3f/255\n",
                        gi_error, ao_error);
            check(gi_error < 1.0, "SDF 钳制 2m 对 GI 影响有界（<1/255）");
            check(ao_error < 1.0, "SDF 钳制 2m 对 AO 影响有界（<1/255）");
        }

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
                renderer.prepareClusterCulling(commands, scene, camera);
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
                    total += std::abs(giChannel(result, index, c) - giChannel(raw, index, c));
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
            int non_finite = 0;
            double max_value = 0.0;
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
                        const double value = giChannel(output.accumulated_, index, c);
                        if (!std::isfinite(value)) {
                            ++non_finite;
                        }
                        frame_sum += value;
                        max_value = std::max(max_value, value);
                    }
                }
                const double frame_mean = frame_sum / (static_cast<double>(kSize) * kSize * 3.0);
                mean_sum += frame_mean;
                mean_sq += frame_mean * frame_mean;
                ++soak_samples;
            }
            const double mean = mean_sum / static_cast<double>(soak_samples);
            const double variance = mean_sq / static_cast<double>(soak_samples) - mean * mean;
            std::printf("[INFO] 轨道 soak：%d 帧，末段均值=%.3f 均值方差=%.5f 最大像素=%.1f 非有限=%d\n",
                        kSoakFrames, mean, variance, max_value, non_finite);
            check(mean > 0.5 && mean < 40.0, "轨道 soak 期间 GI 均值保持有界");
            check(variance < 1.0, "轨道 soak 末段帧间均值稳定");
            check(non_finite == 0 && max_value < 4.0 * 255.0, "轨道 soak 无 NaN/发散（HDR 三次反弹上限）");
        }

        // 7. 解析炉膛：封闭灰盒（ρ=0.6）多次反弹应等于解析级数
        //    ρ + ρ² + ... + ρ^N；同时验证 HDR 输出超过 8 位 1.0。
        {
            GeometryData furnace_geometry = makeCubeData();
            for (std::size_t i = 0; i + 2 < furnace_geometry.indices_.size(); i += 3) {
                std::swap(furnace_geometry.indices_[i + 1], furnace_geometry.indices_[i + 2]);
            }
            const glm::mat4 furnace_transform = glm::scale(glm::mat4(1.0f), glm::vec3(3.0f));
            // 体积必须包住 6m 炉膛，否则光线在到达对面墙前离开 SDF
            const glm::vec3 furnace_min{-4.0f};
            const glm::vec3 furnace_max{4.0f};
            constexpr float kFurnaceAlbedo = 0.6f;
            const gfx::SdfMeshInstance furnace_instances[] = {
                {furnace_geometry.vertices_, furnace_geometry.indices_, furnace_transform,
                 glm::vec3(kFurnaceAlbedo)}};
            const gfx::SdfVolume furnace_volume =
                gfx::buildSceneSdf(furnace_instances, furnace_min, furnace_max, 32);
            rhi::TextureDesc furnace_sdf_desc{};
            furnace_sdf_desc.size_ = {32, 32};
            furnace_sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
            furnace_sdf_desc.pixels_ = std::as_bytes(std::span(furnace_volume.pixels_));
            furnace_sdf_desc.volume_ = true;
            furnace_sdf_desc.depth_ = 32;
            furnace_sdf_desc.generateMipmaps_ = false;
            const auto furnace_sdf = device->createTexture(furnace_sdf_desc);

            scene::Scene furnace_scene;
            const auto furnace_mesh = std::make_shared<gfx::Mesh>(
                *device, furnace_geometry.vertices_, furnace_geometry.indices_);
            auto furnace_material = std::make_shared<gfx::Material>();
            furnace_material->base_color_ = glm::vec3(kFurnaceAlbedo);
            furnace_material->double_sided_ = true;
            const auto furnace_entity = furnace_scene.createEntity();
            furnace_scene.getEntity(furnace_entity)
                ->add<gfx::MeshComponent>(furnace_mesh, furnace_material, "furnace", "furnace");
            furnace_scene.getEntity(furnace_entity)->transform().scale_ = glm::vec3(3.0f);

            gfx::Camera furnace_camera;
            furnace_camera.setPerspective(60.0f, 0.1f, 20.0f);
            furnace_camera.setAspectRatio(1.0f);
            furnace_camera.setPosition({0.0f, 0.0f, 0.0f});
            furnace_camera.setTarget({0.0f, 0.0f, -1.0f});

            constexpr int kFurnaceFrames = 64;
            const glm::mat4 furnace_vp =
                furnace_camera.projectionMatrix() * furnace_camera.viewMatrix();
            const std::uint32_t center_index = (kSize / 2U) * kSize + kSize / 2U;
            const auto run_furnace = [&](gfx::GiPass& pass, std::uint32_t bounces) {
                pass.setBounceCount(bounces);
                pass.resetHistory();
                for (int frame = 0; frame < kFurnaceFrames; ++frame) {
                    device->beginFrame();
                    {
                        rhi::CommandList& cmd = device->commandList();
                        rhi::RenderTarget* targets[] = {color_target.get()};
                        rhi::RenderPassDesc pass_desc{};
                        pass_desc.color_targets_ = targets;
                        pass_desc.depth_target_ = depth_target.get();
                        pass_desc.clear_depth_ = true;
                        pass_desc.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f,
                                                  .blue_ = 0.0f, .alpha_ = 1.0f};
                        cmd.beginPass(pass_desc);
                        (void)renderer.render(cmd, {kSize, kSize}, furnace_scene,
                                              furnace_camera);
                        cmd.endPass();
                    }
                    pass.render(device->commandList(), *depth_target, *furnace_sdf,
                                furnace_min, furnace_max - furnace_min, furnace_vp,
                                furnace_camera.position());
                    device->endFrame();
                }
                device->waitIdle();
                const std::vector<std::byte> pixels =
                    readTextureData(*device, pass.result());
                return giChannel(pixels, center_index, 0) / 255.0;
            };

            gfx::GiPass furnace_gi1(*device, OW_SHADER_DIR, {kSize, kSize});
            gfx::GiPass furnace_gi4(*device, OW_SHADER_DIR, {kSize, kSize});
            const double measured1 = run_furnace(furnace_gi1, 1);
            const double measured4 = run_furnace(furnace_gi4, 4);
            const double analytic1 = kFurnaceAlbedo;
            const double analytic4 = kFurnaceAlbedo + kFurnaceAlbedo * kFurnaceAlbedo +
                                     kFurnaceAlbedo * kFurnaceAlbedo * kFurnaceAlbedo +
                                     kFurnaceAlbedo * kFurnaceAlbedo * kFurnaceAlbedo *
                                         kFurnaceAlbedo;
            std::printf("[INFO] 炉膛解析：1 次反弹 实测=%.3f 解析=%.3f；"
                        "4 次反弹 实测=%.3f 解析=%.3f（ρ=%.2f）\n",
                        measured1, analytic1, measured4, analytic4, kFurnaceAlbedo);
            check(std::abs(measured1 - analytic1) < 0.03, "单次反弹能量接近解析值");
            check(std::abs(measured4 - analytic4) < 0.08, "四次反弹能量接近解析级数");
            check(measured4 > measured1 + 0.5, "多次反弹累积能量显著高于单次");
            check(measured4 > 1.05, "HDR GI 超过 8 位上限（线性 1.0）");
        }

        // 8. 屏外/自发光：红色 SDF-only 外壳（emission=2, albedo=0.5）包围可见
        //    灰色地面。单次反弹入射 = E + ρ；N 次反弹 = E(1+ρ+…+ρ^(N-1)) +
        //    (ρ+…+ρ^N)。外壳不在渲染场景中，验证 SDF GI 不依赖屏幕空间颜色。
        {
            GeometryData floor_geometry = makePlaneData(4.0f);
            GeometryData shell_geometry = makeCubeData();
            for (std::size_t i = 0; i + 2 < shell_geometry.indices_.size(); i += 3) {
                std::swap(shell_geometry.indices_[i + 1], shell_geometry.indices_[i + 2]);
            }
            const glm::mat4 shell_transform = glm::scale(glm::mat4(1.0f), glm::vec3(4.0f));
            const glm::vec3 sdf_min{-3.0f};
            const glm::vec3 sdf_max{3.0f};
            const glm::vec3 kShellAlbedo{0.5f, 0.0f, 0.0f};
            const auto make_shell_instances = [&](float emission) {
                auto instances = std::array<gfx::SdfMeshInstance, 2>{{
                    {floor_geometry.vertices_, floor_geometry.indices_, glm::mat4(1.0f),
                     kShellAlbedo, nullptr, 0, 0, glm::vec3(emission, 0.0f, 0.0f)},
                    {shell_geometry.vertices_, shell_geometry.indices_, shell_transform,
                     kShellAlbedo, nullptr, 0, 0, glm::vec3(emission, 0.0f, 0.0f)},
                }};
                return instances;
            };
            const auto shell2 = make_shell_instances(2.0f);
            const auto shell4 = make_shell_instances(4.0f);
            const std::array<gfx::SdfMeshInstance, 1> floor_only = {{
                {floor_geometry.vertices_, floor_geometry.indices_, glm::mat4(1.0f),
                 kShellAlbedo, nullptr, 0, 0, glm::vec3(2.0f, 0.0f, 0.0f)},
            }};

            struct GiSdf {
                std::unique_ptr<rhi::Texture> distance;
                std::unique_ptr<rhi::Texture> emission;
            };
            const auto build_gi_sdf = [&](const gfx::SdfMeshInstance* instances,
                                          std::size_t count) {
                const gfx::SdfVolume volume =
                    gfx::buildSceneSdf(std::span(instances, count), sdf_min, sdf_max, 32);
                rhi::TextureDesc desc{};
                desc.size_ = {32, 32};
                desc.format_ = rhi::TextureFormat::Rgba32Float;
                desc.volume_ = true;
                desc.depth_ = 32;
                desc.generateMipmaps_ = false;
                desc.pixels_ = std::as_bytes(std::span(volume.pixels_));
                GiSdf result;
                result.distance = device->createTexture(desc);
                desc.pixels_ = std::as_bytes(std::span(volume.emission_));
                result.emission = device->createTexture(desc);
                return result;
            };
            GiSdf shell2_sdf = build_gi_sdf(shell2.data(), shell2.size());
            GiSdf shell4_sdf = build_gi_sdf(shell4.data(), shell4.size());
            GiSdf empty_sdf = build_gi_sdf(floor_only.data(), floor_only.size());

            scene::Scene floor_scene;
            const auto floor_mesh = std::make_shared<gfx::Mesh>(
                *device, floor_geometry.vertices_, floor_geometry.indices_);
            auto floor_material = std::make_shared<gfx::Material>();
            floor_material->base_color_ = kShellAlbedo;
            const auto floor_entity = floor_scene.createEntity();
            floor_scene.getEntity(floor_entity)
                ->add<gfx::MeshComponent>(floor_mesh, floor_material, "floor", "floor");

            gfx::Camera floor_camera;
            floor_camera.setPerspective(55.0f, 0.1f, 20.0f);
            floor_camera.setAspectRatio(1.0f);
            floor_camera.setPosition({0.0f, 2.0f, 2.5f});
            floor_camera.setTarget({0.0f, 0.0f, 0.0f});
            const glm::mat4 floor_vp =
                floor_camera.projectionMatrix() * floor_camera.viewMatrix();
            constexpr int kOffscreenFrames = 64;
            const std::uint32_t floor_center = (kSize / 2U) * kSize + kSize / 2U;

            const auto run_offscreen = [&](GiSdf& sdf, std::uint32_t bounces) {
                gfx::GiPass pass(*device, OW_SHADER_DIR, {kSize, kSize});
                pass.setBounceCount(bounces);
                for (int frame = 0; frame < kOffscreenFrames; ++frame) {
                    device->beginFrame();
                    {
                        rhi::CommandList& cmd = device->commandList();
                        rhi::RenderTarget* targets[] = {color_target.get()};
                        rhi::RenderPassDesc pass_desc{};
                        pass_desc.color_targets_ = targets;
                        pass_desc.depth_target_ = depth_target.get();
                        cmd.beginPass(pass_desc);
                        (void)renderer.render(cmd, {kSize, kSize}, floor_scene, floor_camera);
                        cmd.endPass();
                    }
                    pass.render(device->commandList(), *depth_target, *sdf.distance, sdf_min,
                                sdf_max - sdf_min, floor_vp, floor_camera.position(),
                                sdf.emission.get());
                    device->endFrame();
                }
                device->waitIdle();
                const std::vector<std::byte> pixels =
                    readTextureData(*device, pass.result());
                return glm::vec3(
                    static_cast<float>(giChannel(pixels, floor_center, 0) / 255.0),
                    static_cast<float>(giChannel(pixels, floor_center, 1) / 255.0),
                    static_cast<float>(giChannel(pixels, floor_center, 2) / 255.0));
            };

            const glm::vec3 lit1 = run_offscreen(shell2_sdf, 1);
            const glm::vec3 lit4 = run_offscreen(shell2_sdf, 4);
            const glm::vec3 dynamic = run_offscreen(shell4_sdf, 4);
            const glm::vec3 unlit = run_offscreen(empty_sdf, 4);
            const double rho = kShellAlbedo.r;
            const double emission_series =
                2.0 * (1.0 + rho + rho * rho + rho * rho * rho);
            const double albedo_series = rho + rho * rho + rho * rho * rho +
                                         rho * rho * rho * rho;
            const double analytic1 = 2.0 + rho;
            const double analytic4 = emission_series + albedo_series;
            const double analytic_dynamic = 2.0 * emission_series + albedo_series;
            std::printf("[INFO] 屏外自发光：1 次=%.3f(解析 %.3f)，4 次=%.3f(解析 %.3f)，"
                        "E=4 时=%.3f(解析 %.3f)，无外壳=%.3f\n",
                        lit1.r, analytic1, lit4.r, analytic4, dynamic.r,
                        analytic_dynamic, unlit.r);
            check(std::abs(lit1.r - analytic1) < 0.1, "单次反弹：自发光+反照率能量正确");
            check(std::abs(lit4.r - analytic4) < 0.15, "四次反弹：自发光多反弹解析级数正确");
            check(std::abs(dynamic.r - analytic_dynamic) < 0.2,
                  "动态提高发光强度后 GI 按解析级数增长");
            check(lit4.g < 0.1f && lit4.b < 0.1f, "屏外贡献保持红色");
            check(unlit.r < 0.1f, "移除屏外外壳后无泄漏能量");
        }

        // 9. 显式世界空间 GI 缓存：可见地面的 GI 写入世界网格；相机离开后
        //    同一世界位置仍能查询到缓存值（不随屏幕像素消失）。
        {
            GeometryData floor_geometry = makePlaneData(4.0f);
            GeometryData shell_geometry = makeCubeData();
            for (std::size_t i = 0; i + 2 < shell_geometry.indices_.size(); i += 3) {
                std::swap(shell_geometry.indices_[i + 1], shell_geometry.indices_[i + 2]);
            }
            const glm::vec3 cache_min{-3.0f};
            const glm::vec3 cache_max{3.0f};
            const glm::vec3 shell_emission{2.0f, 0.0f, 0.0f};
            const gfx::SdfMeshInstance cache_instances[] = {
                {floor_geometry.vertices_, floor_geometry.indices_, glm::mat4(1.0f),
                 glm::vec3(0.5f)},
                {shell_geometry.vertices_, shell_geometry.indices_,
                 glm::scale(glm::mat4(1.0f), glm::vec3(4.0f)), glm::vec3(0.5f),
                 nullptr, 0, 0, shell_emission}};
            const gfx::SdfVolume cache_volume =
                gfx::buildSceneSdf(cache_instances, cache_min, cache_max, 32);
            rhi::TextureDesc cache_sdf_desc{};
            cache_sdf_desc.size_ = {32, 32};
            cache_sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
            cache_sdf_desc.pixels_ = std::as_bytes(std::span(cache_volume.pixels_));
            cache_sdf_desc.volume_ = true;
            cache_sdf_desc.depth_ = 32;
            cache_sdf_desc.generateMipmaps_ = false;
            const auto cache_sdf = device->createTexture(cache_sdf_desc);
            cache_sdf_desc.pixels_ = std::as_bytes(std::span(cache_volume.emission_));
            const auto cache_emission = device->createTexture(cache_sdf_desc);

            scene::Scene floor_scene;
            const auto floor_mesh = std::make_shared<gfx::Mesh>(
                *device, floor_geometry.vertices_, floor_geometry.indices_);
            auto floor_material = std::make_shared<gfx::Material>();
            floor_material->base_color_ = glm::vec3(0.5f);
            const auto floor_entity = floor_scene.createEntity();
            floor_scene.getEntity(floor_entity)
                ->add<gfx::MeshComponent>(floor_mesh, floor_material, "floor", "floor");

            gfx::Camera cache_camera;
            cache_camera.setPerspective(55.0f, 0.1f, 20.0f);
            cache_camera.setAspectRatio(1.0f);
            cache_camera.setPosition({0.0f, 2.0f, 2.5f});
            cache_camera.setTarget({0.0f, 0.0f, 0.0f});
            const glm::mat4 cache_vp =
                cache_camera.projectionMatrix() * cache_camera.viewMatrix();

            gfx::GiPass cache_gi(*device, OW_SHADER_DIR, {kSize, kSize});
            cache_gi.setBounceCount(1);
            // 自定义世界 GI 范围/分辨率：重建 3D 纹理，bounds 供 Renderer 采样
            cache_gi.setWorldGiBounds({-12.0f, -3.0f, -12.0f}, {24.0f, 10.0f, 24.0f},
                                      32);
            check(cache_gi.worldGiBoundsMin() == glm::vec3(-12.0f, -3.0f, -12.0f),
                  "世界 GI 自定义包围盒最小");
            check(cache_gi.worldGiBoundsSize() == glm::vec3(24.0f, 10.0f, 24.0f),
                  "世界 GI 自定义包围盒尺寸");
            check(cache_gi.worldGiResolution() == 32, "世界 GI 自定义分辨率");
            check(cache_gi.worldGiTexture() != nullptr &&
                      cache_gi.worldGiTexture()->size().width_ == 32,
                  "世界 GI 纹理按分辨率重建");
            bool gi_invalid = false;
            try {
                cache_gi.setWorldGiBounds({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, 8);
            } catch (const std::invalid_argument&) {
                gi_invalid = true;
            }
            check(gi_invalid, "世界 GI 非法分辨率拒绝");
            const auto render_cache_frames = [&](int count) {
                for (int i = 0; i < count; ++i) {
                    device->beginFrame();
                    rhi::CommandList& cmd = device->commandList();
                    rhi::RenderTarget* targets[] = {color_target.get()};
                    rhi::RenderPassDesc pass_desc{};
                    pass_desc.color_targets_ = targets;
                    pass_desc.depth_target_ = depth_target.get();
                    cmd.beginPass(pass_desc);
                    (void)renderer.render(cmd, {kSize, kSize}, floor_scene, cache_camera);
                    cmd.endPass();
                    cache_gi.render(cmd, *depth_target, *cache_sdf, cache_min,
                                    cache_max - cache_min, cache_vp,
                                    cache_camera.position(), cache_emission.get());
                    device->endFrame();
                }
                device->waitIdle();
            };
            render_cache_frames(16);
            check(cache_gi.hasWorldGi(), "GPU 世界 GI 缓存纹理已创建");

            // 相机抬头离开地面（地面离开屏幕）；GPU 缓存只写有几何的像素，
            // 地面体素保留。相机返回后不再运行屏幕 GI，仅用世界缓存点亮地面。
            cache_camera.setTarget({0.0f, 8.0f, 2.5f});
            render_cache_frames(4);
            cache_camera.setTarget({0.0f, 0.0f, 0.0f});
            renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);
            renderer.setAmbient({0.0f, 0.0f, 0.0f});
            renderer.setGiTexture(nullptr);
            const auto render_floor_once = [&]() {
                device->beginFrame();
                rhi::CommandList& cmd = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass_desc{};
                pass_desc.color_targets_ = targets;
                pass_desc.depth_target_ = depth_target.get();
                pass_desc.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                          .alpha_ = 1.0f};
                cmd.beginPass(pass_desc);
                (void)renderer.render(cmd, {kSize, kSize}, floor_scene, cache_camera);
                cmd.endPass();
                device->endFrame();
                device->waitIdle();
                std::vector<std::byte> pixels;
                device->readTexture(*color_target, pixels);
                const std::uint32_t index = (kSize / 2U) * kSize + kSize / 2U;
                return std::array<int, 3>{
                    static_cast<int>(pixels[index * 4U]),       // R
                    static_cast<int>(pixels[index * 4U + 1U]),  // G
                    static_cast<int>(pixels[index * 4U + 2U])}; // B
            };
            renderer.setWorldGi(cache_gi.worldGiTexture(), cache_gi.worldGiBoundsMin(),
                                cache_gi.worldGiBoundsSize());
            const auto cached_lit = render_floor_once();
            renderer.setWorldGi(nullptr, cache_gi.worldGiBoundsMin(),
                                cache_gi.worldGiBoundsSize());
            const auto cached_unlit = render_floor_once();
            std::printf("[INFO] 世界 GI 像素：缓存 R=%d G=%d B=%d；无缓存 R=%d G=%d B=%d\n",
                        cached_lit[0], cached_lit[1], cached_lit[2], cached_unlit[0],
                        cached_unlit[1], cached_unlit[2]);
            check(cached_lit[0] > cached_lit[1] + 20, "世界 GI 缓存让返回后的地面偏红");
            check(cached_lit[0] > cached_unlit[0] + 20,
                  "有缓存比无缓存的地面明显更亮");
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
