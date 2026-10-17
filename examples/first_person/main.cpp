// OverWriteEngine 第一人称：按引擎标准流程走通"窗口 + 摄像机 + 主循环 + 渲染"。
// 运行：ow_first_person [--frames N] [--no-validation]
//   --frames N        渲染 N 帧后自动退出（默认 0=一直运行）；冒烟验证用
//   --no-validation   关闭 Vulkan 验证层
// 退出码：验证层上报 error 时为 1，干净退出为 0（可用于自动化检查）。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow_engine.hpp>

#include "physics_body.hpp"
#include "physics_query.hpp"
#include "spin_component.hpp"
#include "water_component.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建（着色器路径由构建系统注入）"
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
            std::printf("用法：ow_sandbox [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    // 1. 初始化引擎（平台层）
    ow::gfx::Platform platform;

    // 2. 创建窗口与渲染后端（当前唯一后端：Vulkan）
    ow::gfx::Window window("OverWriteEngine 第一人称", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.06f, .green_ = 0.07f, .blue_ = 0.10f, .alpha_ = 1.0f});

    // 3. 创建虚拟摄像机（第一人称：人眼高度，初始注视 +Z）
    ow::gfx::Camera camera;
    camera.setPerspective(60.0f, 0.1f, 200.0f);
    camera.setPosition({0.0f, 1.7f, 0.0f});

    // 4. 绑定虚拟摄像机到窗口（投影宽高比随窗口尺寸自动变化）
    camera.bindToWindow(window);

    // 5. 其他：搭建简单场景（棋盘地面 + 物理下落参照物 + 中心旋转体；网格为共享资产）
    const std::shared_ptr<ow::gfx::Mesh> ground_mesh =
        ow::gfx::Mesh::createCheckerboard(*device, 40.0f, 40);
    const std::shared_ptr<ow::gfx::Mesh> cube_mesh = ow::gfx::Mesh::createCube(*device);

    ow::scene::Scene scene;
    const auto ground = scene.createEntity();  // 地面：y=0 平面
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh);

    // 前两个从空中落下（物理插件驱动），其余初始贴地
    const glm::vec3 cube_positions[] = {
        {-3.0f, 4.0f, 4.0f},   {3.0f, 6.5f, 4.0f},   {-5.0f, 0.5f, 9.0f},
        {5.0f, 0.5f, 9.0f},    {-2.0f, 0.5f, 14.0f}, {2.0f, 0.5f, 14.0f},
        {-7.0f, 0.5f, 16.0f},  {7.0f, 0.5f, 16.0f},
    };
    for (const glm::vec3& position : cube_positions) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->add<ow::gfx::MeshComponent>(cube_mesh);
        entity->transform().position_ = position;
        (void)entity->add<physics_plugin::RigidBody>();  // 默认 0.5 半尺寸
    }

    // 中心旋转体：放大、由旋转插件驱动（不参与物理）
    const auto spinning = scene.createEntity();
    {
        auto* entity = scene.getEntity(spinning);
        entity->add<ow::gfx::MeshComponent>(cube_mesh);
        entity->transform().position_ = {0.0f, 0.9f, 8.0f};
        entity->transform().scale_ = {1.8f, 1.8f, 1.8f};
        auto& spin = entity->add<spin_plugin::SpinComponent>();
        spin.angular_velocity_ = {0.15f, 0.9f, 0.25f};
    }

    // 水塘：动态波浪水面（水体插件驱动）
    const auto pond = scene.createEntity();
    {
        auto* entity = scene.getEntity(pond);
        entity->transform().position_ = {0.0f, 0.12f, 14.0f};
        auto& water = entity->add<water_plugin::Water>();
        water.grid_size_ = 32;
        water.extent_ = 10.0f;
        water_plugin::initializeWater(water, *device);
        entity->add<ow::gfx::MeshComponent>(water.mesh_);
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    OW_LOG_INFO("引擎启动完成：OverWriteEngine {}（{} 个实体）", ow::version(), scene.entityCount());

    // 6. 主循环
    ow::input::Input input;

    // 引擎内置插件：链接即安装（CMake 已链接 physics / spin）
    ow::plugin::Context plugin_context{
        .scene = &scene,
        .camera = &camera,
        .window = &window,
        .device = device.get(),
        .renderer = &renderer,
        .input = &input,
    };
    ow::plugin::PluginHost plugins(plugin_context);
    plugins.start();

    const auto start_time = std::chrono::steady_clock::now();
    auto fps_window_start = start_time;
    int frames_since_log = 0;
    int frame = 0;

    // 第一人称控制器状态
    glm::vec3 camera_position{0.0f, 1.7f, 0.0f};
    float camera_yaw = 0.0f;    // 水平朝向（弧度，绕 Y 轴；0 = 朝 +Z）
    float camera_pitch = 0.0f;  // 俯仰（弧度）
    float camera_fov = 60.0f;
    float last_seconds = 0.0f;
    float splash_timer = 1.0f;  // 水面涟漪计时

    while (!window.closeRequested()) {
        // 输入采集：先开新帧，再把事件全部喂给输入系统
        input.beginFrame();
        ow::gfx::WindowEvent event;
        while (window.pollEvent(event)) {
            input.processEvent(event);
        }
        // ESC：已捕获鼠标时先释放；未捕获时退出程序
        if (input.keyPressed(ow::input::Key::Escape)) {
            if (window.relativeMouseMode()) {
                window.setRelativeMouseMode(false);
            } else {
                window.requestClose();
            }
        }
        // 左键点击窗口：进入第一人称鼠标捕获
        if (!window.relativeMouseMode() &&
            input.mouseButtonPressed(ow::input::MouseButton::Left)) {
            window.setRelativeMouseMode(true);
        }
        if (window.closeRequested()) {
            break;
        }

        // 7. 其他：第一人称控制
        const auto now_time = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now_time - start_time).count();
        const float delta_seconds = seconds - last_seconds;
        last_seconds = seconds;

        // 插件更新：物理与旋转驱动场景实体
        plugins.update(delta_seconds);

        // 视角：仅在鼠标捕获状态下跟随鼠标
        if (window.relativeMouseMode()) {
            camera_yaw -= input.mouseDelta().x * 0.0025f;
            camera_pitch -= input.mouseDelta().y * 0.0025f;
        }
        camera_pitch = std::clamp(camera_pitch, -1.55f, 1.55f);  // ±89°，避免翻转

        // 朝向与水平移动基（W/S 沿视线平面走，不往天上飞）
        const glm::vec3 forward{std::cos(camera_pitch) * std::sin(camera_yaw),
                                std::sin(camera_pitch),
                                std::cos(camera_pitch) * std::cos(camera_yaw)};
        const glm::vec3 forward_flat =
            glm::normalize(glm::vec3{std::sin(camera_yaw), 0.0f, std::cos(camera_yaw)});
        const glm::vec3 right_flat = glm::cross(forward_flat, glm::vec3{0.0f, 1.0f, 0.0f});

        glm::vec3 move{0.0f};
        if (input.keyDown(ow::input::Key::W)) {
            move += forward_flat;
        }
        if (input.keyDown(ow::input::Key::S)) {
            move -= forward_flat;
        }
        if (input.keyDown(ow::input::Key::D)) {
            move += right_flat;
        }
        if (input.keyDown(ow::input::Key::A)) {
            move -= right_flat;
        }
        if (input.keyDown(ow::input::Key::Space)) {
            move += glm::vec3{0.0f, 1.0f, 0.0f};
        }
        if (input.keyDown(ow::input::Key::LeftCtrl)) {
            move -= glm::vec3{0.0f, 1.0f, 0.0f};
        }
        float speed = 5.0f;
        if (input.keyDown(ow::input::Key::LeftShift)) {
            speed *= 3.0f;  // 冲刺
        }
        // 移动：分轴碰撞滑动（相机半径 0.35m，被刚体阻挡时沿墙滑行）
        constexpr float CAMERA_RADIUS = 0.35f;
        if (glm::length(move) > 0.0f) {
            const glm::vec3 delta = glm::normalize(move) * speed * delta_seconds;
            if (!physics_plugin::overlapSphere(
                    {camera_position.x + delta.x, camera_position.y, camera_position.z},
                    CAMERA_RADIUS)) {
                camera_position.x += delta.x;
            }
            if (!physics_plugin::overlapSphere(
                    {camera_position.x, camera_position.y, camera_position.z + delta.z},
                    CAMERA_RADIUS)) {
                camera_position.z += delta.z;
            }
            if (!physics_plugin::overlapSphere(
                    {camera_position.x, camera_position.y + delta.y, camera_position.z},
                    CAMERA_RADIUS)) {
                camera_position.y += delta.y;
            }
        }
        camera_position.y = std::max(camera_position.y, 0.2f);  // 不许穿到地面下

        // 滚轮调视场角
        camera_fov -= input.wheelDelta() * 2.0f;
        camera_fov = std::clamp(camera_fov, 25.0f, 90.0f);

        camera.setPosition(camera_position);
        camera.setTarget(camera_position + forward);
        camera.setPerspective(camera_fov, 0.1f, 200.0f);

        // 水体：每 2 秒在水面投下一处涟漪
        splash_timer -= delta_seconds;
        if (splash_timer <= 0.0f) {
            splash_timer = 2.0f;
            if (ow::scene::Entity* pond_entity = scene.getEntity(pond)) {
                if (auto* water = pond_entity->get<water_plugin::Water>()) {
                    water_plugin::splash(*water, std::sin(seconds * 1.7f) * 3.0f,
                                         std::cos(seconds * 2.3f) * 3.0f, 0.15f);
                }
            }
        }

        // 8. 渲染
        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));  // 最小化或重建中：稍后重试
            continue;
        }
        renderer.render(device->commandList(), device->extent(), scene, camera);
        device->endFrame();

        ++frame;
        ++frames_since_log;
        const auto now = std::chrono::steady_clock::now();
        const float elapsed = std::chrono::duration<float>(now - fps_window_start).count();
        if (elapsed >= 1.0f) {
            OW_LOG_INFO("FPS {:.1f}（分辨率 {}x{}，宽高比 {:.3f}）", frames_since_log / elapsed,
                        device->extent().width_, device->extent().height_, camera.aspectRatio());
            fps_window_start = now;
            frames_since_log = 0;
        }

        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    // 退出：先停插件（物理/旋转），再等待所有在途帧完成
    plugins.stop();
    device->waitIdle();

    const std::uint32_t validation_errors = device->validationErrorCount();
    if (validation_errors > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", validation_errors);
        return 1;
    }
    OW_LOG_INFO("干净退出：本次共渲染 {} 帧", frame);
    return 0;
}
