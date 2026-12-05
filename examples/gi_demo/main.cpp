// GI 示例：场景 SDF + 屏幕空间路径追踪 GI + 时间累积 + 材质接入。
// 场景几何同时用于 GPU 网格与 CPU SDF 构建（单一来源，避免形状不一致）。
// 运行：ow_gi_demo [--frames N] [--no-validation]；空格切换 GI，ESC 退出。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/gi_pass.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/post_process.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/sdf.hpp>
#include <ow/gfx/sdf_clipmap.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/task.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

struct Options {
    int frames = 0;
    bool validation = true;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation = false;
        } else if (arg == "--help") {
            std::printf("用法：ow_gi_demo [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

// CPU 几何：同一份数据既上传 GPU 网格，也用于构建场景 SDF
struct Geometry {
    std::vector<ow::gfx::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

Geometry makePlane(float size) {
    const float half = size * 0.5f;
    const glm::vec3 normal{0.0f, 1.0f, 0.0f};
    const glm::vec3 white{1.0f};
    Geometry data;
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
Geometry makeBox(float half) {
    const glm::vec3 white{1.0f};
    Geometry data;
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

struct BoxInstance {
    Geometry geometry_;
    glm::vec3 position_{0.0f};
    glm::vec3 albedo_{0.8f};
};

} // namespace

int main(int argc, char** argv) {
    using namespace ow;

    const Options options = parseOptions(argc, argv);

    gfx::Platform platform;
    gfx::Window window("OverWriteEngine GI", 1280, 720);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
        .sample_count_ = 1,  // GiPass 采样单采样深度
    });
    if (device == nullptr) {
        OW_LOG_ERROR("Vulkan 设备创建失败");
        return 1;
    }
    device->setClearColor({.red_ = 0.04f, .green_ = 0.05f, .blue_ = 0.07f, .alpha_ = 1.0f});

    gfx::Camera camera;
    camera.setPerspective(48.0f, 0.1f, 120.0f);
    camera.bindToWindow(window);

    // 场景：地面 + 四个彩色盒子（几何同时用于网格与 SDF）
    const Geometry ground_geometry = makePlane(24.0f);
    const std::array<BoxInstance, 4> boxes = {{
        {makeBox(0.75f), {-2.2f, 0.75f, 0.0f}, {0.92f, 0.12f, 0.08f}},
        {makeBox(0.5f), {2.2f, 0.5f, 0.6f}, {0.1f, 0.8f, 0.25f}},
        {makeBox(0.35f), {0.4f, 0.35f, 1.9f}, {0.15f, 0.3f, 0.95f}},
        {makeBox(1.0f), {0.2f, 1.0f, -3.0f}, {0.75f, 0.75f, 0.78f}},
    }};

    scene::Scene scene;
    const auto ground_mesh = std::make_shared<gfx::Mesh>(
        *device, ground_geometry.vertices_, ground_geometry.indices_);
    auto ground_material = std::make_shared<gfx::Material>();
    ground_material->base_color_ = glm::vec3(0.55f, 0.57f, 0.6f);
    const auto ground_entity = scene.createEntity();
    scene.getEntity(ground_entity)
        ->add<gfx::MeshComponent>(ground_mesh, ground_material, "ground", "ground");

    for (std::size_t i = 0; i < boxes.size(); ++i) {
        const auto mesh = std::make_shared<gfx::Mesh>(*device, boxes[i].geometry_.vertices_,
                                                      boxes[i].geometry_.indices_);
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = boxes[i].albedo_;
        const auto entity = scene.createEntity();
        scene.getEntity(entity)->add<gfx::MeshComponent>(mesh, material, "box", "box");
        scene.getEntity(entity)->transform().position_ = boxes[i].position_;
    }

    // 场景 SDF：与渲染几何同源
    std::vector<gfx::SdfMeshInstance> sdf_instances;
    sdf_instances.push_back({ground_geometry.vertices_, ground_geometry.indices_,
                             glm::mat4(1.0f), glm::vec3(0.55f, 0.57f, 0.6f)});
    for (const BoxInstance& box : boxes) {
        sdf_instances.push_back(
            {box.geometry_.vertices_, box.geometry_.indices_,
             glm::translate(glm::mat4(1.0f), box.position_), box.albedo_});
    }
    // 大世界 SDF clipmap：固定 64^3 体积跟随相机，超过阈值时后台重建
    TaskScheduler scheduler(2);
    gfx::SceneSdfClipmap clipmap(scheduler, {
                                                .resolution_ = 64,
                                                .extent_ = 32.0f,
                                                .recenter_fraction_ = 0.25f,
                                            });
    camera.setPosition({0.0f, 4.3f, 9.0f});
    camera.setTarget({0.0f, 0.9f, 0.0f});
    clipmap.update(camera.position(), sdf_instances);
    clipmap.wait();
    const gfx::SdfVolume& initial_volume = clipmap.volume();
    rhi::TextureDesc sdf_desc{};
    sdf_desc.size_ = {64, 64};
    sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
    sdf_desc.pixels_ = std::as_bytes(std::span(initial_volume.pixels_));
    sdf_desc.volume_ = true;
    sdf_desc.depth_ = 64;
    sdf_desc.generateMipmaps_ = false;
    const auto sdf_texture = std::make_shared<gfx::Texture>(device->createTexture(sdf_desc));

    gfx::Renderer renderer(*device, OW_SHADER_DIR, device->swapchainFormat());
    renderer.setSunDirection(glm::vec3(0.35f, 0.85f, 0.4f));
    renderer.setSunColor({1.0f, 0.97f, 0.92f}, 1.5f);
    renderer.setAmbient({0.1f, 0.11f, 0.14f});
    // 材质 SDF AO 与 GiPass 共用同一个相机跟随体积
    renderer.setSceneSdf(sdf_texture, clipmap.volume().bounds_min_,
                         clipmap.volume().bounds_max_);

    rhi::Extent2D extent = device->extent();
    auto color_target = device->createRenderTarget(
        {.size_ = extent, .format_ = device->swapchainFormat()});
    auto depth_target = device->createRenderTarget(
        {.size_ = extent, .format_ = rhi::RenderTargetFormat::Depth32Float});

    gfx::GiPass gi_pass(*device, OW_SHADER_DIR, extent);
    gfx::PostProcess post_process(*device, OW_SHADER_DIR, extent);

    input::Input input;
    bool gi_enabled = true;
    OW_LOG_INFO("GI 示例：空格切换 GI，相机自动环绕，ESC 退出");

    const auto start_time = std::chrono::steady_clock::now();
    auto fps_window = start_time;
    int frames_since_log = 0;
    int frame = 0;
    int stream_count = 0;
    glm::vec3 last_center = clipmap.center();

    while (!window.closeRequested()) {
        input.beginFrame();
        gfx::WindowEvent event;
        while (window.pollEvent(event)) {
            input.processEvent(event);
        }
        if (input.keyPressed(input::Key::Escape)) {
            window.requestClose();
            break;
        }
        if (input.keyPressed(input::Key::Space)) {
            gi_enabled = !gi_enabled;
            OW_LOG_INFO("GI {}", gi_enabled ? "开启" : "关闭（退回每像素 SDF GI）");
        }

        const auto now = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now - start_time).count();
        // 自动测试用帧驱动（保证 60 帧内多次跨越流送阈值）；交互模式用真实时间
        const float angle = options.frames > 0 ? static_cast<float>(frame) * 0.05f
                                               : seconds * 0.16f;
        camera.setPosition({std::sin(angle) * 9.0f, 4.3f, std::cos(angle) * 9.0f});
        camera.setTarget({0.0f, 0.9f, 0.0f});

        // 相机移动超过阈值：应用后台重建的大世界 SDF 体积并上传纹理
        if (clipmap.update(camera.position(), sdf_instances)) {
            device->updateTexture(sdf_texture->rhiTexture(),
                                  std::as_bytes(std::span(clipmap.volume().pixels_)));
            renderer.setSceneSdf(sdf_texture, clipmap.volume().bounds_min_,
                                 clipmap.volume().bounds_max_);
            last_center = clipmap.center();
            ++stream_count;
            const auto& rebuild = clipmap.lastRebuildStats();
            const std::size_t total = rebuild.reused_voxels_ + rebuild.rebuilt_voxels_;
            OW_LOG_INFO("SDF 流送 #{}：中心 ({:.1f}, {:.1f}, {:.1f})，重叠复用 {:.0f}%",
                        stream_count, last_center.x, last_center.y, last_center.z,
                        total > 0 ? 100.0 * static_cast<double>(rebuild.reused_voxels_) /
                                        static_cast<double>(total)
                                  : 0.0);
        }

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        extent = device->extent();
        if (extent.width_ != color_target->size().width_ ||
            extent.height_ != color_target->size().height_) {
            device->waitIdle();
            color_target = device->createRenderTarget(
                {.size_ = extent, .format_ = device->swapchainFormat()});
            depth_target = device->createRenderTarget(
                {.size_ = extent, .format_ = rhi::RenderTargetFormat::Depth32Float});
            gi_pass.resize(extent);
            post_process.resize(extent);
        }

        rhi::CommandList& commands = device->commandList();
        // 材质使用上一帧的累积 GI（首帧 GI 尚未生成，退回每像素 SDF GI）
        renderer.setGiTexture(gi_enabled && gi_pass.frameIndex() > 0 ? &gi_pass.result() : nullptr);

        renderer.renderShadow(commands, scene, camera);

        std::array<rhi::RenderTarget*, 1> targets{color_target.get()};
        rhi::RenderPassDesc scene_pass{};
        scene_pass.color_targets_ = targets;
        scene_pass.depth_target_ = depth_target.get();
        scene_pass.clear_color_ = {.red_ = 0.04f, .green_ = 0.05f, .blue_ = 0.07f, .alpha_ = 1.0f};
        renderer.prepareClusterCulling(commands, scene, camera);
        commands.beginPass(scene_pass);
        (void)renderer.render(commands, extent, scene, camera);
        commands.endPass();

        // 屏幕空间路径追踪 GI：用本帧深度更新累积结果，供下一帧材质采样
        gi_pass.render(commands, *depth_target, sdf_texture->rhiTexture(),
                       clipmap.volume().bounds_min_,
                       clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_,
                       camera.projectionMatrix() * camera.viewMatrix(), camera.position());

        post_process.prepare(commands, *color_target);
        device->beginSwapchainPass();
        post_process.composite(commands, *color_target);
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        ++frames_since_log;
        const float elapsed = std::chrono::duration<float>(now - fps_window).count();
        if (elapsed >= 3.0f) {
            OW_LOG_INFO("FPS {:.1f}（GI {}，第 {} 帧）", frames_since_log / elapsed,
                        gi_enabled ? "on" : "off", frame);
            fps_window = now;
            frames_since_log = 0;
        }
        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    device->waitIdle();
    clipmap.wait();
    // 退出前把最后一个完成的体积也应用掉（保证短帧数运行也能验证流送链路）
    if (clipmap.hasVolume() && clipmap.center() != last_center) {
        device->updateTexture(sdf_texture->rhiTexture(),
                              std::as_bytes(std::span(clipmap.volume().pixels_)));
        renderer.setSceneSdf(sdf_texture, clipmap.volume().bounds_min_,
                             clipmap.volume().bounds_max_);
        last_center = clipmap.center();
        ++stream_count;
        const auto& rebuild = clipmap.lastRebuildStats();
        const std::size_t total = rebuild.reused_voxels_ + rebuild.rebuilt_voxels_;
        OW_LOG_INFO("SDF 流送 #{}（退出前应用）：中心 ({:.1f}, {:.1f}, {:.1f})，重叠复用 {:.0f}%",
                    stream_count, last_center.x, last_center.y, last_center.z,
                    total > 0 ? 100.0 * static_cast<double>(rebuild.reused_voxels_) /
                                    static_cast<double>(total)
                              : 0.0);
    }
    OW_LOG_INFO("流送统计：应用 {} 次，最后中心 ({:.1f}, {:.1f}, {:.1f})", stream_count,
                clipmap.center().x, clipmap.center().y, clipmap.center().z);
    if (options.frames > 0 && stream_count == 0) {
        OW_LOG_ERROR("流送自检失败：{} 帧内没有应用新的 SDF 体积", frame);
        return 1;
    }
    if (device->validationErrorCount() > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", device->validationErrorCount());
        return 1;
    }
    OW_LOG_INFO("干净退出：共渲染 {} 帧", frame);
    return 0;
}
