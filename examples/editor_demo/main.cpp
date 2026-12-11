// 场景编辑器（最小版本）：实体列表、变换编辑、添加/删除、JSON 保存/加载。
// Gizmo：G 平移 / R 旋转 / S 缩放（世界轴/局部轴可切换；旋转用四元数增量合成）。
// 运行：ow_editor_demo [--self-test] [--frames N] [--no-validation]
// 操作：F1 面板开关；F5 保存 editor_scene.json；F9 加载；Esc 退出。
// 自检：--self-test 自动保存 → 修改 → 加载 → 校验实体数与位置后退出（无需交互）。

#include <ow/asset/asset_manager.hpp>
#include <ow/debug/overlay.hpp>
#include <ow/editor/gizmo_math.hpp>
#include <ow/editor/selection.hpp>
#include <ow/editor/undo_stack.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/image_decode.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/mesh_loader.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>
#include <ow_engine.hpp>

#include <imgui.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <format>
#include <map>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

struct Options {
    int frames = 0;
    bool validation = true;
    bool self_test = false;
    bool self_test_import = false;
    bool self_test_hierarchy = false;
    bool self_test_tree = false;
    bool self_test_box = false;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation = false;
        } else if (arg == "--self-test") {
            options.self_test = true;
        } else if (arg == "--self-test-import") {
            options.self_test_import = true;
        } else if (arg == "--self-test-hierarchy") {
            options.self_test_hierarchy = true;
        } else if (arg == "--self-test-tree") {
            options.self_test_tree = true;
        } else if (arg == "--self-test-box") {
            options.self_test_box = true;
        } else if (arg == "--help") {
            std::printf(
                "用法：ow_editor_demo [--self-test] [--self-test-import] [--self-test-hierarchy] [--self-test-tree] [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

struct EntityRow {
    ow::life::Handle<ow::scene::Entity> handle_;
    int depth_ = 0;
    bool has_children_ = false;
    bool collapsed_ = false;
};

// 按父子关系把实体展平成绘制行（深度优先，保持创建顺序）；
// collapsed 存放折叠节点的实体索引，只影响可见行并保持父节点本身可见。
std::vector<EntityRow> flattenHierarchy(
    const ow::scene::Scene& scene,
    const std::unordered_set<std::uint32_t>& collapsed) {
    std::unordered_map<std::uint32_t, std::vector<ow::life::Handle<ow::scene::Entity>>>
        children;
    std::vector<ow::life::Handle<ow::scene::Entity>> roots;
    scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                            const ow::scene::Entity&) {
        const auto parent = scene.parentOf(handle);
        if (parent.has_value()) {
            children[parent->index].push_back(handle);
        } else {
            roots.push_back(handle);
        }
    });
    std::vector<EntityRow> rows;
    rows.reserve(scene.entityCount());
    std::function<void(ow::life::Handle<ow::scene::Entity>, int)> visit =
        [&](ow::life::Handle<ow::scene::Entity> handle, int depth) {
            const auto it = children.find(handle.index);
            const bool has_children = it != children.end() && !it->second.empty();
            const bool is_collapsed = has_children && collapsed.contains(handle.index);
            rows.push_back(EntityRow{handle, depth, has_children, is_collapsed});
            if (has_children && !is_collapsed) {
                for (const auto child : it->second) {
                    visit(child, depth + 1);
                }
            }
        };
    for (const auto root : roots) {
        visit(root, 0);
    }
    return rows;
}

// 收集以 root 为根的子树（深度优先，包含 root 本身）
std::vector<ow::life::Handle<ow::scene::Entity>> collectSubtree(
    const ow::scene::Scene& scene,
    ow::life::Handle<ow::scene::Entity> root) {
    std::unordered_map<std::uint32_t, std::vector<ow::life::Handle<ow::scene::Entity>>>
        children;
    scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                            const ow::scene::Entity&) {
        const auto parent = scene.parentOf(handle);
        if (parent.has_value()) {
            children[parent->index].push_back(handle);
        }
    });
    std::vector<ow::life::Handle<ow::scene::Entity>> result{root};
    std::function<void(ow::life::Handle<ow::scene::Entity>)> visit =
        [&](ow::life::Handle<ow::scene::Entity> handle) {
            const auto it = children.find(handle.index);
            if (it == children.end()) {
                return;
            }
            for (const auto child : it->second) {
                result.push_back(child);
                visit(child);
            }
        };
    visit(root);
    return result;
}

constexpr const char* kScenePath = "editor_scene.json";

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    if (options.self_test_tree) {
        ow::scene::Scene tree;
        const auto root = tree.createEntity();
        const auto child = tree.createEntity();
        const auto grandchild = tree.createEntity();
        const auto other = tree.createEntity();
        tree.setParent(child, root);
        tree.setParent(grandchild, child);

        std::unordered_set<std::uint32_t> collapsed;
        std::vector<EntityRow> rows = flattenHierarchy(tree, collapsed);
        bool ok = rows.size() == 4 && rows[0].handle_ == root && rows[0].depth_ == 0 &&
                  rows[0].has_children_ && rows[1].handle_ == child && rows[1].depth_ == 1 &&
                  rows[2].handle_ == grandchild && rows[2].depth_ == 2 &&
                  rows[3].handle_ == other && rows[3].depth_ == 0;
        collapsed.insert(root.index);
        rows = flattenHierarchy(tree, collapsed);
        ok = ok && rows.size() == 2 && rows[0].handle_ == root && rows[0].collapsed_ &&
             rows[1].handle_ == other;
        collapsed.clear();
        collapsed.insert(child.index);
        rows = flattenHierarchy(tree, collapsed);
        ok = ok && rows.size() == 3 && rows[0].handle_ == root && rows[1].handle_ == child &&
             rows[1].collapsed_ && rows[2].handle_ == other;
        const auto subtree = collectSubtree(tree, root);
        const auto child_subtree = collectSubtree(tree, child);
        ok = ok && subtree.size() == 3 && subtree[0] == root && subtree[1] == child &&
             subtree[2] == grandchild && child_subtree.size() == 2 &&
             collectSubtree(tree, grandchild).size() == 1;
        if (ok) {
            std::printf("[OK] 层级树自检：深度、折叠、可见行与子树多选\n");
            return 0;
        }
        std::printf("[FAIL] 层级树自检失败\n");
        return 1;
    }

    if (options.self_test_box) {
        ow::scene::Scene box_scene;
        const auto left = box_scene.createEntity();
        box_scene.getEntity(left)->transform().position_ = {-1.0f, 0.0f, 0.0f};
        const auto center = box_scene.createEntity();
        box_scene.getEntity(center)->transform().position_ = {0.0f, 0.0f, 0.0f};
        const auto right = box_scene.createEntity();
        box_scene.getEntity(right)->transform().position_ = {1.0f, 0.0f, 0.0f};
        const auto hidden = box_scene.createEntity();
        box_scene.getEntity(hidden)->transform().position_ = {-1.0f, 0.0f, 0.0f};
        box_scene.getEntity(hidden)->setVisible(false);
        const auto behind = box_scene.createEntity();
        box_scene.getEntity(behind)->transform().position_ = {0.0f, 0.0f, 10.0f};

        ow::gfx::Camera box_camera;
        box_camera.setPerspective(45.0f, 0.1f, 100.0f);
        box_camera.setAspectRatio(1.0f);
        box_camera.setPosition({0.0f, 0.0f, 5.0f});
        box_camera.setTarget({0.0f, 0.0f, 0.0f});
        const glm::mat4 view_projection =
            box_camera.projectionMatrix() * box_camera.viewMatrix();
        const glm::vec2 viewport{100.0f, 100.0f};

        ow::editor::Selection selection;
        ow::editor::boxSelect(box_scene, view_projection, {0.0f, 0.0f}, viewport,
                              viewport, selection);
        bool ok = selection.size() == 3 && selection.contains(left) &&
                  selection.contains(center) && selection.contains(right) &&
                  !selection.contains(hidden) && !selection.contains(behind);
        ow::editor::boxSelect(box_scene, view_projection, {45.0f, 45.0f}, {55.0f, 55.0f},
                              viewport, selection);
        ok = ok && selection.size() == 1 && selection.contains(center);
        selection.clear();
        selection.add(left);
        ow::editor::boxSelect(box_scene, view_projection, {60.0f, 40.0f}, {90.0f, 60.0f},
                              viewport, selection, /*additive=*/true);
        ok = ok && selection.size() == 2 && selection.contains(left) &&
             selection.contains(right);
        if (ok) {
            std::printf("[OK] 框选自检：矩形命中、隐藏/相机后方过滤与追加\n");
            return 0;
        }
        std::printf("[FAIL] 框选自检失败\n");
        return 1;
    }

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 场景编辑器", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.055f, .green_ = 0.065f, .blue_ = 0.09f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(50.0f, 0.1f, 200.0f);
    camera.bindToWindow(window);
    camera.setPosition({7.0f, 5.0f, 9.0f});
    camera.setTarget({0.0f, 0.8f, 0.0f});

    // 资产：内置几何与共享材质（序列化只保存名字，加载后经 AssetManager 解析）
    ow::asset::AssetManager assets;
    const auto cube_mesh = ow::gfx::Mesh::createCube(*device);
    const auto sphere_mesh = ow::gfx::Mesh::createSphere(*device, 0.6f, 20, 12);
    const auto ground_mesh = ow::gfx::Mesh::createCheckerboard(*device, 24.0f, 24);
    assets.add("cube", cube_mesh);
    assets.add("sphere", sphere_mesh);
    assets.add("ground", ground_mesh);

    const auto cube_material = std::make_shared<ow::gfx::Material>();
    cube_material->base_color_ = glm::vec3(0.55f, 0.68f, 0.82f);
    cube_material->specular_ = 0.35f;
    cube_material->shininess_ = 24.0f;
    assets.add("cube_mat", cube_material);

    const auto sphere_material = std::make_shared<ow::gfx::Material>();
    sphere_material->shading_ = ow::gfx::ShadingModel::Pbr;
    sphere_material->base_color_ = glm::vec3(0.85f, 0.55f, 0.25f);
    sphere_material->metallic_ = 0.4f;
    sphere_material->roughness_ = 0.35f;
    assets.add("sphere_mat", sphere_material);

    const auto ground_material = std::make_shared<ow::gfx::Material>();
    ground_material->base_color_ = glm::vec3(0.34f, 0.36f, 0.42f);
    ground_material->specular_ = 0.08f;
    ground_material->shininess_ = 12.0f;
    ground_material->uv_scale_ = glm::vec2(6.0f);
    assets.add("ground_mat", ground_material);

    ow::scene::Scene scene;
    const auto add_cube = [&](const glm::vec3& position) {
        const auto handle = scene.createEntity();
        ow::scene::Entity* entity = scene.getEntity(handle);
        entity->transform().position_ = position;
        entity->transform().rotation_ =
            glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        entity->add<ow::gfx::MeshComponent>(cube_mesh, cube_material, "cube", "cube_mat");
        return handle;
    };

    {
        const auto ground = scene.createEntity();
        scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, ground_material,
                                                             "ground", "ground_mat");
        add_cube({-2.0f, 0.5f, 0.0f});
        add_cube({0.0f, 0.5f, -2.0f});
        add_cube({2.0f, 0.5f, 0.0f});
        const auto sphere = scene.createEntity();
        ow::scene::Entity* entity = scene.getEntity(sphere);
        entity->transform().position_ = {0.0f, 0.8f, 2.0f};
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, sphere_material, "sphere",
                                            "sphere_mat");
    }

    // 自检模式：保存 → 修改 → 加载 → 校验（不渲染，便于自动化）
    if (options.self_test) {
        int failures = 0;
        try {
            const std::size_t before = scene.entityCount();
            ow::scene::saveSceneFile(scene, kScenePath);
            // 修改一个实体位置，加载后应被存档覆盖
            bool moved = false;
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>,
                                    ow::scene::Entity& entity) {
                if (!moved) {
                    entity.transform().position_ = {99.0f, 99.0f, 99.0f};
                    moved = true;
                }
            });
            ow::scene::loadSceneFile(scene, kScenePath);
            ow::gfx::resolveSceneAssets(scene, assets, *device);
            const std::size_t after = scene.entityCount();
            if (before != after) {
                std::fprintf(stderr, "[FAIL] 实体数不一致：%zu -> %zu\n", before, after);
                ++failures;
            }
            bool has_ground = false;
            bool has_moved = false;
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>,
                                    ow::scene::Entity& entity) {
                if (const auto* mesh = entity.get<ow::gfx::MeshComponent>()) {
                    if (mesh->asset_name_ == "ground") {
                        has_ground = true;
                    }
                    if (mesh->asset_name_ == "cube" &&
                        entity.transform().position_.x > 90.0f) {
                        has_moved = true;
                    }
                }
            });
            if (!has_ground) {
                std::fprintf(stderr, "[FAIL] 加载后地面实体丢失\n");
                ++failures;
            }
            if (has_moved) {
                std::fprintf(stderr, "[FAIL] 加载未覆盖运行时修改\n");
                ++failures;
            }

            // gizmo 拖拽数学 + 保存回归：模拟平面拖拽后保存/加载，位置保持
            ow::life::Handle<ow::scene::Entity> target_handle{};
            glm::vec3 moved_position(0.0f);
            bool dragged = false;
            bool has_target = false;
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                    ow::scene::Entity& entity) {
                if (dragged) {
                    return;
                }
                const auto* mesh = entity.get<ow::gfx::MeshComponent>();
                if (mesh == nullptr || mesh->asset_name_ != "cube") {
                    return;
                }
                const glm::vec3 before = entity.transform().position_;
                const glm::mat4 inverse_vp =
                    glm::inverse(camera.projectionMatrix() * camera.viewMatrix());
                const ow::editor::Ray start_ray =
                    ow::editor::screenRay(inverse_vp, 0.0f, 0.0f);
                const ow::editor::Ray current_ray =
                    ow::editor::screenRay(inverse_vp, 0.1f, 0.1f);
                const glm::vec3 normal = glm::normalize(camera.target() - camera.position());
                glm::vec3 hit_start(0.0f);
                glm::vec3 hit_current(0.0f);
                if (ow::editor::rayPlaneIntersection(start_ray, normal, before, hit_start) &&
                    ow::editor::rayPlaneIntersection(current_ray, normal, before,
                                                     hit_current)) {
                    entity.transform().position_ = before + (hit_current - hit_start);
                    moved_position = entity.transform().position_;
                    target_handle = handle;
                    dragged = true;
                    has_target = true;
                }
            });
            if (!dragged) {
                std::fprintf(stderr, "[FAIL] gizmo 拖拽模拟失败（无可用 cube）\n");
                ++failures;
            } else {
                ow::scene::saveSceneFile(scene, kScenePath);
                ow::scene::loadSceneFile(scene, kScenePath);
                ow::gfx::resolveSceneAssets(scene, assets, *device);
                bool persisted = false;
                scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>,
                                        const ow::scene::Entity& entity) {
                    const auto* mesh = entity.get<ow::gfx::MeshComponent>();
                    if (mesh != nullptr && mesh->asset_name_ == "cube" &&
                        glm::length(entity.transform().position_ - moved_position) < 1e-3f) {
                        persisted = true;
                    }
                });
                if (!persisted) {
                    std::fprintf(stderr, "[FAIL] 拖拽结果未持久化\n");
                    ++failures;
                }
            }

            // 旋转/缩放数学 + 持久化：世界轴增量旋转与轴向缩放保存后应保持
            if (has_target) {
                // 上一次 load 已重建实体，target_handle 失效：按修改后的位置查找
                ow::life::Handle<ow::scene::Entity> primary_handle{};
                bool primary_found = false;
                scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                        const ow::scene::Entity& candidate) {
                    if (primary_found) {
                        return;
                    }
                    const auto* candidate_mesh = candidate.get<ow::gfx::MeshComponent>();
                    if (candidate_mesh != nullptr &&
                        candidate_mesh->asset_name_ == "cube" &&
                        glm::length(candidate.transform().position_ - moved_position) < 1e-3f) {
                        primary_handle = handle;
                        primary_found = true;
                    }
                });
                if (ow::scene::Entity* entity = scene.getEntity(primary_handle)) {
                    const glm::vec3 pivot = entity->transform().position_;
                    const glm::quat start_rotation = entity->transform().rotation_;
                    const glm::vec3 axis(0.0f, 1.0f, 0.0f);
                    const float angle = ow::editor::rotationAngleOnAxis(
                        axis, pivot, pivot + glm::vec3(1.0f, 0.0f, 0.0f),
                        pivot + glm::vec3(0.0f, 0.0f, -1.0f));
                    if (std::abs(angle - glm::half_pi<float>()) > 1e-3f) {
                        std::fprintf(stderr, "[FAIL] 旋转 gizmo 数学：期望 +90°，得到 %.3f\n",
                                     static_cast<double>(angle));
                        ++failures;
                    }
                    entity->transform().rotation_ =
                        glm::angleAxis(angle, axis) * start_rotation;
                    const float factor = ow::editor::scaleFactorAlongAxis(0.75f, 1.5f);
                    entity->transform().scale_ =
                        glm::max(entity->transform().scale_ * factor, glm::vec3(0.01f));
                    const glm::quat expected_rotation = entity->transform().rotation_;
                    const glm::vec3 expected_scale = entity->transform().scale_;

                    ow::scene::saveSceneFile(scene, kScenePath);
                    ow::scene::loadSceneFile(scene, kScenePath);
                    ow::gfx::resolveSceneAssets(scene, assets, *device);
                    // load 重建了实体，原句柄失效：按修改后的位置重新查找 cube
                    ow::life::Handle<ow::scene::Entity> reloaded_handle{};
                    bool reloaded_found = false;
                    scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                            const ow::scene::Entity& candidate) {
                        if (reloaded_found) {
                            return;
                        }
                        const auto* candidate_mesh = candidate.get<ow::gfx::MeshComponent>();
                        if (candidate_mesh != nullptr &&
                            candidate_mesh->asset_name_ == "cube" &&
                            glm::length(candidate.transform().position_ - moved_position) <
                                1e-3f) {
                            reloaded_handle = handle;
                            reloaded_found = true;
                        }
                    });
                    bool rotation_persisted = false;
                    bool scale_persisted = false;
                    if (const ow::scene::Entity* reloaded =
                            scene.getEntity(reloaded_handle)) {
                        rotation_persisted =
                            std::abs(glm::dot(reloaded->transform().rotation_,
                                              expected_rotation)) > 0.9999f;
                        scale_persisted = glm::length(reloaded->transform().scale_ -
                                                      expected_scale) < 1e-3f;
                    }
                    if (!rotation_persisted) {
                        std::fprintf(stderr, "[FAIL] 旋转未持久化\n");
                        ++failures;
                    }
                    if (!scale_persisted) {
                        std::fprintf(stderr, "[FAIL] 缩放未持久化\n");
                        ++failures;
                    }
                }
            }
        // 运行时导入：Box.glb 可解析出子网格
        try {
            const auto imported_parts = ow::gfx::loadModelParts(
                std::string(OW_ASSET_DIR) + "/models/Box.glb");
            if (imported_parts.empty()) {
                std::fprintf(stderr, "[FAIL] 模型导入：Box.glb 没有子网格\n");
                ++failures;
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "[FAIL] 模型导入解析失败：%s\n", error.what());
            ++failures;
        }
        // 局部轴：纯数学断言（不依赖场景实体，避免重建句柄后跳过）
        {
            const glm::quat yaw90 =
                glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::vec3 local_x = glm::normalize(yaw90 * glm::vec3(1.0f, 0.0f, 0.0f));
            if (glm::length(local_x - glm::vec3(0.0f, 0.0f, -1.0f)) > 1e-4f) {
                std::fprintf(stderr, "[FAIL] 局部轴：绕 Y 90° 后局部 X 期望 -Z\n");
                ++failures;
            }
            // 非单位四元数：先归一化再旋转
            const glm::quat scaled = yaw90 * 2.0f;
            const glm::vec3 scaled_x = glm::normalize(
                glm::normalize(scaled) * glm::vec3(1.0f, 0.0f, 0.0f));
            if (glm::length(scaled_x - glm::vec3(0.0f, 0.0f, -1.0f)) > 1e-4f) {
                std::fprintf(stderr, "[FAIL] 局部轴：非单位四元数未归一化\n");
                ++failures;
            }
        }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "[FAIL] 场景自检异常：%s\n", error.what());
            ++failures;
        }
        if (failures == 0) {
            std::printf("[OK] editor 场景保存/加载自检通过（%s）\n", kScenePath);
            return 0;
        }
        return 1;
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.4f, 0.9f, 0.35f}));
    renderer.setSunColor({1.0f, 0.95f, 0.86f}, 1.6f);
    renderer.setAmbient({0.22f, 0.25f, 0.3f});

    ow::input::Input input;

    ow::editor::Selection selection;  // 多选集合（主选中 = 属性面板/gizmo 对象）
    std::unordered_set<std::uint32_t> collapsed_entities;  // 层级树折叠节点
    std::string status = "就绪";
    const auto is_selected = [&](ow::life::Handle<ow::scene::Entity> handle) {
        return selection.contains(handle);
    };
    const auto select_only = [&](ow::life::Handle<ow::scene::Entity> handle) {
        selection.select(handle);
    };
    const auto toggle_selection = [&](ow::life::Handle<ow::scene::Entity> handle) {
        selection.toggle(handle);
    };
    const auto clear_selection = [&] {
        selection.clear();
    };
    // 运行时导入：把外部模型（OBJ/GLTF/GLB/FBX）的每个子网格注册为资产并实例化。
    // 每次导入按模型 AABB 宽度推进落点，同一模型的子网格共享位置（保持相对布局）。
    struct ImportedModel {
        std::string path;
        float x = 0.0f;
        std::vector<ow::life::Handle<ow::scene::Entity>> entities;
    };
    std::vector<ImportedModel> imported_models;
    std::size_t import_serial = 0;
    float next_import_x = 0.0f;
    const auto import_model = [&](const std::string& path,
                                  std::optional<float> fixed_x = std::nullopt)
        -> ImportedModel {
        const std::vector<ow::gfx::SubMeshData> parts = ow::gfx::loadModelParts(path);
        if (parts.empty()) {
            throw std::runtime_error("模型没有可渲染的子网格");
        }
        float min_x = std::numeric_limits<float>::max();
        float max_x = std::numeric_limits<float>::lowest();
        for (const ow::gfx::SubMeshData& part : parts) {
            for (const ow::gfx::Vertex& vertex : part.geometry_.vertices_) {
                min_x = std::min(min_x, vertex.position_.x);
                max_x = std::max(max_x, vertex.position_.x);
            }
        }
        // 用世界空间右边界推进：先对齐局部 min_x，再留 1m 间隙
        const bool finite_bounds = std::isfinite(min_x) && std::isfinite(max_x);
        const float local_min = finite_bounds ? min_x : -1.0f;
        const float local_max = finite_bounds ? max_x : 1.0f;
        const float import_x = fixed_x.value_or(next_import_x - local_min);
        if (!fixed_x.has_value()) {
            next_import_x = import_x + local_max + 1.0f;
        }
        const std::string base = std::filesystem::path(path).stem().string();
        // 同一次导入内共享贴图：多 primitive 引用同一图像只上传一份
        std::map<std::pair<const ow::gfx::ModelImage*, bool>,
                 std::shared_ptr<ow::gfx::Texture>>
            texture_cache;
        const auto texture_for = [&](const std::shared_ptr<ow::gfx::ModelImage>& image,
                                     bool srgb) -> std::shared_ptr<ow::gfx::Texture> {
            if (image == nullptr) {
                return nullptr;
            }
            auto& cached = texture_cache[{image.get(), srgb}];
            if (cached == nullptr) {
                cached = ow::gfx::createTextureFromImage(*device, *image, srgb);
            }
            return cached;
        };
        ImportedModel imported;
        imported.path = path;
        imported.x = import_x;
        for (const ow::gfx::SubMeshData& part : parts) {
            const std::size_t slot = import_serial++;
            const std::string mesh_name = std::format("{}_import{}_mesh", base, slot);
            const std::string material_name = std::format("{}_import{}_mat", base, slot);
            auto mesh = std::make_shared<ow::gfx::Mesh>(*device, part.geometry_.vertices_,
                                                        part.geometry_.indices_);
            auto material = std::make_shared<ow::gfx::Material>();
            material->shading_ = ow::gfx::ShadingModel::Pbr;
            material->base_color_ = glm::vec3(part.material_.base_color_);
            material->metallic_ = part.material_.metallic_;
            material->roughness_ = part.material_.roughness_;
            material->alpha_cutoff_ = part.material_.alpha_cutoff_;
            material->double_sided_ = part.material_.double_sided_;
            if (part.material_.alpha_blend_) {
                material->alpha_ = std::min(part.material_.base_color_.a, 0.99f);
            }
            if (part.material_.albedo_image_ != nullptr) {
                material->albedo_ = texture_for(part.material_.albedo_image_, true);
            }
            if (part.material_.normal_image_ != nullptr) {
                material->normal_ = texture_for(part.material_.normal_image_, false);
            }
            if (part.material_.metallic_roughness_image_ != nullptr) {
                material->metallic_roughness_ =
                    texture_for(part.material_.metallic_roughness_image_, false);
            }
            if (part.material_.occlusion_image_ != nullptr) {
                material->occlusion_ =
                    texture_for(part.material_.occlusion_image_, false);
            }
            if (part.material_.emissive_image_ != nullptr) {
                material->emissive_ = texture_for(part.material_.emissive_image_, true);
            }
            if (glm::length(part.material_.emissive_color_) > 0.0f) {
                material->emission_ = part.material_.emissive_color_;
            }
            assets.add(mesh_name, mesh);
            assets.add(material_name, material);
            const auto handle = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(handle);
            entity->transform().position_ = glm::vec3(import_x, 0.5f, 0.0f);
            entity->add<ow::gfx::MeshComponent>(mesh, material, mesh_name, material_name);
            select_only(handle);
            imported.entities.push_back(handle);
        }
        return imported;
    };

    // 重导入：销毁旧实体后在同一落点重新加载，保持位置与子网格数量
    const auto reimport_model = [&](std::size_t index) -> std::string {
        if (index >= imported_models.size()) {
            return "没有可重导入的模型";
        }
        ImportedModel previous = std::move(imported_models[index]);
        imported_models.erase(imported_models.begin() +
                              static_cast<std::ptrdiff_t>(index));
        for (const ow::life::Handle<ow::scene::Entity>& handle : previous.entities) {
            scene.destroyEntity(handle);
        }
        scene.collect();
        ImportedModel refreshed = import_model(previous.path, previous.x);
        imported_models.insert(imported_models.begin() +
                                   static_cast<std::ptrdiff_t>(index),
                               std::move(refreshed));
        return std::format("已重导入 {}（{} 个网格块）", previous.path,
                           imported_models[index].entities.size());
    };

    if (options.self_test_import) {
        bool ok = false;
        try {
            imported_models.push_back(
                import_model(std::string(OW_ASSET_DIR) + "/models/Box.glb"));
            const ImportedModel& first = imported_models.front();
            const ow::life::Handle<ow::scene::Entity> old_handle = first.entities.front();
            const std::size_t old_count = first.entities.size();
            const glm::vec3 old_position =
                scene.getEntity(old_handle)->transform().position_;
            reimport_model(0);
            const ImportedModel& refreshed = imported_models.front();
            const glm::vec3 new_position =
                scene.getEntity(refreshed.entities.front())->transform().position_;
            ok = imported_models.size() == 1 &&
                 refreshed.entities.size() == old_count &&
                 scene.getEntity(old_handle) == nullptr &&
                 glm::distance(new_position, old_position) < 1e-5f;
        } catch (const std::exception& error) {
            std::printf("[FAIL] 重导入自检异常：%s\n", error.what());
            return 1;
        }
        if (ok) {
            std::printf("[OK] 重导入自检：实体数量、位置保持，旧句柄失效\n");
            return 0;
        }
        std::printf("[FAIL] 重导入自检失败\n");
        return 1;
    }
    // 启动时选中第一个网格实体，便于直接看到轴手柄
    scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                            ow::scene::Entity& entity) {
        if (!selection.primary().has_value()) {
            if (const auto* mesh = entity.get<ow::gfx::MeshComponent>();
                mesh != nullptr && mesh->asset_name_ == "cube") {
                select_only(handle);
            }
        }
    });
    ow::editor::UndoStack undo_stack;
    // 设置/清除父级并记录撤销：拖拽与下拉框共用
    const auto set_parent_with_undo = [&](ow::life::Handle<ow::scene::Entity> child,
                                          std::optional<ow::life::Handle<ow::scene::Entity>>
                                              parent) {
        const auto previous = scene.parentOf(child);
        if (parent.has_value()) {
            if (!scene.setParent(child, *parent)) {
                return false;
            }
        } else {
            if (!previous.has_value()) {
                return false;
            }
            scene.clearParent(child);
        }
        undo_stack.push(
            "设置父级",
            [&scene, child, previous] {
                if (previous.has_value()) {
                    scene.setParent(child, *previous);
                } else {
                    scene.clearParent(child);
                }
            },
            [&scene, child, parent] {
                if (parent.has_value()) {
                    scene.setParent(child, *parent);
                } else {
                    scene.clearParent(child);
                }
            });
        return true;
    };

    if (options.self_test_hierarchy) {
        const auto parent = scene.createEntity();
        const auto child = scene.createEntity();
        bool ok = set_parent_with_undo(child, parent) && scene.parentOf(child) == parent;
        undo_stack.undo();
        ok = ok && !scene.parentOf(child).has_value();
        undo_stack.redo();
        ok = ok && scene.parentOf(child) == parent;
        if (ok) {
            std::printf("[OK] 层级撤销自检：设置父级可撤销/重做\n");
            return 0;
        }
        std::printf("[FAIL] 层级撤销自检失败\n");
        return 1;
    }
    bool gizmo_dragging = false;
    int gizmo_drag_axis = -1;
    bool box_selecting = false;
    glm::vec2 box_select_start_{0.0f};
    glm::vec3 gizmo_start_position_{0.0f};
    glm::vec3 gizmo_plane_point_{0.0f};
    glm::vec3 gizmo_plane_normal_{0.0f, 0.0f, 1.0f};
    glm::vec3 gizmo_start_hit_{0.0f};
    ow::editor::Ray gizmo_axis_start_ray_{};
    bool gizmo_visible = false;
    int gizmo_hovered_axis = -1;
    // 变换模式：G 平移 / R 旋转 / S 缩放
    enum class GizmoMode { Translate, Rotate, Scale };
    GizmoMode gizmo_mode = GizmoMode::Translate;
    glm::quat gizmo_start_rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 gizmo_start_scale_{1.0f};
    bool gizmo_scale_uniform = false;
    float gizmo_scale_start_distance = 0.0f;
    // 多选拖拽：记录全部选中实体的起始变换（释放时整体撤销）
    struct GizmoDragStart {
        ow::life::Handle<ow::scene::Entity> handle_{};
        glm::vec3 position_{0.0f};
        glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 scale_{1.0f};
    };
    std::vector<GizmoDragStart> gizmo_drag_starts_;
    glm::vec2 gizmo_origin_screen_{0.0f};
    std::array<glm::vec2, 3> gizmo_axis_screens_{};
    const glm::vec3 kAxisDirs[3] = {glm::vec3(1.0f, 0.0f, 0.0f),
                                    glm::vec3(0.0f, 1.0f, 0.0f),
                                    glm::vec3(0.0f, 0.0f, 1.0f)};
    // 当前 gizmo 轴：世界轴或选中实体的局部轴（每帧更新）
    glm::vec3 gizmo_axes_[3] = {kAxisDirs[0], kAxisDirs[1], kAxisDirs[2]};
    bool gizmo_local_axes_ = false;

    const auto mouseRay = [&]() {
        const float width = static_cast<float>(window.logicalWidth());
        const float height = static_cast<float>(window.logicalHeight());
        if (width <= 0.0f || height <= 0.0f) {
            return ow::editor::Ray{};
        }
        const float ndc_x = input.mousePosition().x / width * 2.0f - 1.0f;
        // GLM 投影为 OpenGL NDC（y 向上），鼠标为 y 向下 → 翻转
        const float ndc_y = 1.0f - input.mousePosition().y / height * 2.0f;
        const glm::mat4 inverse_vp =
            glm::inverse(camera.projectionMatrix() * camera.viewMatrix());
        return ow::editor::screenRay(inverse_vp, ndc_x, ndc_y);
    };

    const auto save_scene = [&] {
        try {
            ow::scene::saveSceneFile(scene, kScenePath);
            status = std::string("已保存 ") + kScenePath;
            OW_LOG_INFO("场景已保存：{}（{} 实体）", kScenePath, scene.entityCount());
        } catch (const std::exception& error) {
            status = std::string("保存失败：") + error.what();
            OW_LOG_ERROR("场景保存失败：{}", error.what());
        }
    };
    const auto load_scene = [&] {
        try {
            ow::scene::loadSceneFile(scene, kScenePath);
            ow::gfx::resolveSceneAssets(scene, assets, *device);
            clear_selection();
            status = std::string("已加载 ") + kScenePath;
            OW_LOG_INFO("场景已加载：{}（{} 实体）", kScenePath, scene.entityCount());
        } catch (const std::exception& error) {
            status = std::string("加载失败：") + error.what();
            OW_LOG_ERROR("场景加载失败：{}", error.what());
        }
    };

    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(true);
        overlay->setPanel([&]() {
            ImGui::Begin("场景编辑器");
            ImGui::Text("实体：%zu | F5 保存 / F9 加载 | 拖拽移动 | Ctrl+Z 撤销", 
                        scene.entityCount());
            ImGui::Separator();
            ImGui::BeginChild("实体列表", ImVec2(240.0f, 300.0f), true);
            const std::vector<EntityRow> rows =
                flattenHierarchy(scene, collapsed_entities);
            for (const EntityRow& row : rows) {
                const auto handle = row.handle_;
                ow::scene::Entity* row_entity = scene.getEntity(handle);
                if (row_entity == nullptr) {
                    continue;
                }
                const auto* mesh = row_entity->get<ow::gfx::MeshComponent>();
                const char* asset =
                    mesh != nullptr && !mesh->asset_name_.empty() ? mesh->asset_name_.c_str()
                                                                  : "entity";
                char label[96];
                std::snprintf(label, sizeof(label), "#%u  %s", handle.index, asset);
                ImGui::PushID(static_cast<int>(handle.index));
                if (row.depth_ > 0) {
                    ImGui::Indent(14.0f * static_cast<float>(row.depth_));
                }
                if (row.has_children_) {
                    if (ImGui::SmallButton(row.collapsed_ ? ">" : "v")) {
                        if (row.collapsed_) {
                            collapsed_entities.erase(handle.index);
                        } else {
                            collapsed_entities.insert(handle.index);
                        }
                    }
                } else {
                    ImGui::Dummy(ImVec2(ImGui::GetFrameHeight(), 0.0f));
                }
                ImGui::SameLine();
                if (ImGui::Selectable(label, is_selected(handle))) {
                    if (ImGui::GetIO().KeyCtrl) {
                        toggle_selection(handle);  // Ctrl+点击：加入/移出多选
                    } else {
                        select_only(handle);
                    }
                }
                if (ImGui::BeginPopupContextItem("entity_menu")) {
                    if (ImGui::MenuItem("选中子树")) {
                        const auto subtree = collectSubtree(scene, handle);
                        selection.clear();
                        // 逆序 toggle，让根最后加入并成为主选中（gizmo/属性面板目标）
                        for (auto it = subtree.rbegin(); it != subtree.rend(); ++it) {
                            selection.toggle(*it);
                        }
                        status = std::format("选中实体 #{} 的子树（{} 个）", handle.index,
                                             subtree.size());
                    }
                    ImGui::EndPopup();
                }
                // 拖拽设置父级：把实体列表项拖到另一项上
                if (ImGui::BeginDragDropSource()) {
                    ImGui::SetDragDropPayload("OW_ENTITY", &handle, sizeof(handle));
                    ImGui::Text("设置为 #%u 的子级", handle.index);
                    ImGui::EndDragDropSource();
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload =
                            ImGui::AcceptDragDropPayload("OW_ENTITY")) {
                        const auto dragged =
                            *static_cast<const ow::life::Handle<ow::scene::Entity>*>(
                                payload->Data);
                        if (set_parent_with_undo(dragged, handle)) {
                            status = std::format("实体 #{} 的父级设为 #{}", dragged.index,
                                                 handle.index);
                        } else {
                            status = "无法设置父级（自指/成环/无效）";
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                if (row.depth_ > 0) {
                    ImGui::Unindent(14.0f * static_cast<float>(row.depth_));
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::BeginGroup();
            ImGui::Text("已选中 %zu 个实体（Ctrl+点击多选）", selection.size());
            if (selection.primary().has_value()) {
                if (ow::scene::Entity* entity = scene.getEntity(*selection.primary())) {
                    auto& transform = entity->transform();
                    ImGui::DragFloat3("位置", &transform.position_.x, 0.05f);
                    glm::vec3 euler = glm::degrees(glm::eulerAngles(transform.rotation_));
                    if (ImGui::DragFloat3("旋转", &euler.x, 0.5f)) {
                        transform.rotation_ = glm::quat(glm::radians(euler));
                    }
                    ImGui::DragFloat3("缩放", &transform.scale_.x, 0.02f, 0.01f, 100.0f);
                    // 父级：子实体世界矩阵叠加在父级上；"无"清除层级
                    const auto current_parent = scene.parentOf(*selection.primary());
                    const std::string parent_label =
                        current_parent.has_value()
                            ? std::format("#{}", current_parent->index)
                            : "无";
                    if (ImGui::BeginCombo("父级", parent_label.c_str())) {
                        if (ImGui::Selectable("无", !current_parent.has_value())) {
                            set_parent_with_undo(*selection.primary(), std::nullopt);
                        }
                        scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                                const ow::scene::Entity&) {
                            if (handle == *selection.primary()) {
                                return;
                            }
                            const bool current = current_parent.has_value() &&
                                                 *current_parent == handle;
                            char label[64];
                            std::snprintf(label, sizeof(label), "#%u", handle.index);
                            if (ImGui::Selectable(label, current)) {
                                set_parent_with_undo(*selection.primary(), handle);
                            }
                        });
                        ImGui::EndCombo();
                    }
                    bool visible = entity->visible();
                    if (ImGui::Checkbox("可见", &visible)) {
                        entity->setVisible(visible);
                    }
                    if (ImGui::Button("删除选中实体")) {
                        const std::size_t removed = selection.size();
                        for (const auto handle : selection.items()) {
                            scene.destroyEntity(handle);
                        }
                        clear_selection();
                        status = std::format("已删除 {} 个实体", removed);
                    }
                }
            } else {
                ImGui::TextUnformatted("未选中实体");
            }
            ImGui::EndGroup();
            ImGui::Separator();
            {
                int mode = static_cast<int>(gizmo_mode);
                ImGui::TextUnformatted("Gizmo 模式");
                ImGui::RadioButton("平移 (G)", &mode, 0);
                ImGui::SameLine();
                ImGui::RadioButton("旋转 (R)", &mode, 1);
                ImGui::SameLine();
                ImGui::RadioButton("缩放 (S)", &mode, 2);
                ImGui::SameLine();
                ImGui::Checkbox("局部坐标", &gizmo_local_axes_);
                gizmo_mode = static_cast<GizmoMode>(mode);
            }
            ImGui::Text("撤销：%zu（%s）| 重做：%zu（%s）", undo_stack.undoCount(),
                        undo_stack.undoName().c_str(), undo_stack.redoCount(),
                        undo_stack.redoName().c_str());
            // 状态必须缓存：按钮点击会改变 count，EndDisabled 不能重新求值
            const bool can_undo = undo_stack.undoCount() > 0;
            if (!can_undo) {
                ImGui::BeginDisabled();
            }
            if (ImGui::Button("撤销 (Ctrl+Z)")) {
                status = "已撤销：\"" + undo_stack.undoName() + "\"";
                undo_stack.undo();
            }
            if (!can_undo) {
                ImGui::EndDisabled();
            }
            ImGui::SameLine();
            const bool can_redo = undo_stack.redoCount() > 0;
            if (!can_redo) {
                ImGui::BeginDisabled();
            }
            if (ImGui::Button("重做 (Ctrl+Shift+Z)")) {
                status = "已重做：\"" + undo_stack.redoName() + "\"";
                undo_stack.redo();
            }
            if (!can_redo) {
                ImGui::EndDisabled();
            }
            if (ImGui::Button("添加立方体")) {
                const auto handle = scene.createEntity();
                ow::scene::Entity* entity = scene.getEntity(handle);
                entity->transform().position_ = {0.0f, 0.5f, 0.0f};
                entity->add<ow::gfx::MeshComponent>(cube_mesh, cube_material, "cube",
                                                    "cube_mat");
                select_only(handle);
                status = "已添加立方体";
            }
            ImGui::SameLine();
            if (ImGui::Button("保存 (F5)")) {
                save_scene();
            }
            ImGui::SameLine();
            if (ImGui::Button("加载 (F9)")) {
                load_scene();
            }
            ImGui::TextUnformatted(status.c_str());
            ImGui::Separator();
            ImGui::TextUnformatted("资产浏览器（点击 Mesh 添加实例）");
            ImGui::BeginChild("资产列表", ImVec2(240.0f, 140.0f), true);
            assets.forEach([&](const std::string& asset_name,
                               const std::type_index& type,
                               const std::shared_ptr<void>& asset) {
                if (type == typeid(ow::gfx::Mesh)) {
                    const std::string label = "+ " + asset_name;
                    if (ImGui::Selectable(label.c_str())) {
                        const auto mesh = std::static_pointer_cast<ow::gfx::Mesh>(asset);
                        // 导入网格的材质名：去掉 _mesh 后缀换 _mat；找不到回退 cube 材质
                        std::string material_name = asset_name;
                        if (material_name.ends_with("_mesh")) {
                            material_name.resize(material_name.size() - 5);
                        }
                        material_name += "_mat";
                        std::shared_ptr<ow::gfx::Material> material =
                            assets.find<ow::gfx::Material>(material_name);
                        if (material == nullptr) {
                            material = cube_material;
                            material_name = "cube_mat";
                        }
                        const auto handle = scene.createEntity();
                        ow::scene::Entity* entity = scene.getEntity(handle);
                        entity->transform().position_ = glm::vec3(0.0f, 0.5f, 0.0f);
                        entity->add<ow::gfx::MeshComponent>(mesh, material, asset_name,
                                                            material_name);
                        select_only(handle);
                        status = "已添加资产实例：" + asset_name;
                    }
                } else {
                    ImGui::TextUnformatted(asset_name.c_str());
                }
            });
            ImGui::EndChild();
            ImGui::Separator();
            ImGui::TextUnformatted("导入模型（OBJ/GLTF/GLB/FBX）");
            static char import_path[512] = OW_ASSET_DIR "/models/Box.glb";
            ImGui::InputText("##import_path", import_path, sizeof(import_path));
            ImGui::SameLine();
            if (ImGui::Button("导入")) {
                try {
                    ImportedModel model = import_model(import_path);
                    status = std::format("已导入 {} 个网格块", model.entities.size());
                    imported_models.push_back(std::move(model));
                } catch (const std::exception& error) {
                    status = std::string("导入失败：") + error.what();
                }
            }
            if (!imported_models.empty()) {
                ImGui::SameLine();
                if (ImGui::Button("重导入最近导入")) {
                    try {
                        status = reimport_model(imported_models.size() - 1);
                    } catch (const std::exception& error) {
                        status = std::string("重导入失败：") + error.what();
                    }
                }
            }
            ImGui::End();
        });
        // 变换手柄：按模式绘制（悬停高亮）
        overlay->setHud([&]() {
            if (box_selecting) {
                auto* box_draw_list = ImGui::GetBackgroundDrawList();
                const ImVec2 start(box_select_start_.x, box_select_start_.y);
                const ImVec2 end(input.mousePosition().x, input.mousePosition().y);
                const ImVec2 minimum(std::min(start.x, end.x), std::min(start.y, end.y));
                const ImVec2 maximum(std::max(start.x, end.x), std::max(start.y, end.y));
                box_draw_list->AddRectFilled(minimum, maximum, IM_COL32(90, 150, 245, 40));
                box_draw_list->AddRect(minimum, maximum, IM_COL32(90, 150, 245, 220));
            }
            if (!gizmo_visible || !selection.primary().has_value()) {
                return;
            }
            const ow::scene::Entity* entity = scene.getEntity(*selection.primary());
            if (entity == nullptr) {
                return;
            }
            auto* draw_list = ImGui::GetBackgroundDrawList();
            const ImU32 colors[3] = {IM_COL32(235, 90, 80, 255), IM_COL32(100, 210, 120, 255),
                                     IM_COL32(90, 150, 245, 255)};
            // 缩放手柄长度与轴手柄一致（1.5 世界单位）
            constexpr float kHandleLength = 1.5f;
            if (gizmo_mode == GizmoMode::Rotate) {
                const glm::mat4 view_projection =
                    camera.projectionMatrix() * camera.viewMatrix();
                const glm::vec2 viewport(static_cast<float>(window.logicalWidth()),
                                         static_cast<float>(window.logicalHeight()));
                const glm::vec3 center = entity->transform().position_;
                constexpr int kSegments = 64;
                for (int axis = 0; axis < 3; ++axis) {
                    const glm::vec3 normal = gizmo_axes_[axis];
                    const glm::vec3 reference = std::abs(normal.y) > 0.9f
                                                    ? glm::vec3(1.0f, 0.0f, 0.0f)
                                                    : glm::vec3(0.0f, 1.0f, 0.0f);
                    const glm::vec3 tangent = glm::normalize(glm::cross(reference, normal));
                    const glm::vec3 bitangent = glm::cross(normal, tangent);
                    ImVec2 points[kSegments + 1];
                    int count = 0;
                    bool visible = true;
                    for (int index = 0; index <= kSegments; ++index) {
                        const float angle = glm::two_pi<float>() * static_cast<float>(index) /
                                            static_cast<float>(kSegments);
                        const glm::vec3 world =
                            center +
                            (tangent * std::cos(angle) + bitangent * std::sin(angle)) *
                                kHandleLength;
                        glm::vec2 screen{0.0f};
                        if (!ow::editor::projectToViewport(view_projection, world, viewport,
                                                           screen)) {
                            visible = false;
                            break;
                        }
                        points[count++] = ImVec2(screen.x, screen.y);
                    }
                    if (visible) {
                        draw_list->AddPolyline(points, count, colors[axis], ImDrawFlags_None,
                                               gizmo_hovered_axis == axis ? 3.0f : 1.5f);
                    }
                }
            } else {
                for (int axis = 0; axis < 3; ++axis) {
                    const float thickness = gizmo_hovered_axis == axis ? 3.0f : 1.5f;
                    draw_list->AddLine(
                        ImVec2(gizmo_origin_screen_.x, gizmo_origin_screen_.y),
                        ImVec2(gizmo_axis_screens_[axis].x, gizmo_axis_screens_[axis].y),
                        colors[axis], thickness);
                }
                if (gizmo_mode == GizmoMode::Scale) {
                    // 轴末端方块 + 中心均匀缩放手柄
                    for (int axis = 0; axis < 3; ++axis) {
                        const ImVec2 end(gizmo_axis_screens_[axis].x,
                                        gizmo_axis_screens_[axis].y);
                        draw_list->AddRectFilled(ImVec2(end.x - 4.0f, end.y - 4.0f),
                                                 ImVec2(end.x + 4.0f, end.y + 4.0f),
                                                 colors[axis]);
                    }
                    const ImU32 center_color =
                        gizmo_hovered_axis == 3 ? IM_COL32(255, 220, 120, 255)
                                                : IM_COL32(210, 210, 210, 255);
                    draw_list->AddRectFilled(
                        ImVec2(gizmo_origin_screen_.x - 4.0f, gizmo_origin_screen_.y - 4.0f),
                        ImVec2(gizmo_origin_screen_.x + 4.0f, gizmo_origin_screen_.y + 4.0f),
                        center_color);
                }
            }
        });
    } catch (const std::exception& error) {
        OW_LOG_WARN("调试 UI 不可用：{}", error.what());
    }

    const auto start_time = std::chrono::steady_clock::now();
    auto last_time = start_time;
    auto fps_window = start_time;
    int frames_since_log = 0;
    int frame = 0;

    while (!window.closeRequested()) {
        input.beginFrame();
        // 清理已销毁实体的选择（撤销/加载/批量删除后句柄可能失效）
        selection.prune([&](ow::life::Handle<ow::scene::Entity> handle) {
            return scene.getEntity(handle) != nullptr;
        });
        // 局部轴：随选中实体旋转；无选中时退回世界轴
        for (int axis = 0; axis < 3; ++axis) {
            gizmo_axes_[axis] = kAxisDirs[axis];
        }
        if (gizmo_local_axes_ && selection.primary().has_value()) {
            if (const ow::scene::Entity* primary = scene.getEntity(*selection.primary())) {
                const glm::quat raw = primary->transform().rotation_;
                const float length = glm::length(raw);
                const glm::quat rotation =
                    length > 1e-6f ? raw / length : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                for (int axis = 0; axis < 3; ++axis) {
                    gizmo_axes_[axis] = glm::normalize(rotation * kAxisDirs[axis]);
                }
            }
        }
        ow::gfx::WindowEvent event;
        while (window.pollEvent(event)) {
            input.processEvent(event);
        }
        if (input.keyPressed(ow::input::Key::Escape)) {
            window.requestClose();
            break;
        }
        if (overlay) {
            if (input.keyPressed(ow::input::Key::F1)) {
                overlay->toggleVisible();
            }
            if (!overlay->wantsKeyboard()) {
                if (input.keyPressed(ow::input::Key::F5)) {
                    save_scene();
                }
                if (input.keyPressed(ow::input::Key::F9)) {
                    load_scene();
                }
                if (input.keyPressed(ow::input::Key::G)) {
                    gizmo_mode = GizmoMode::Translate;
                }
                if (input.keyPressed(ow::input::Key::R)) {
                    gizmo_mode = GizmoMode::Rotate;
                }
                if (input.keyPressed(ow::input::Key::S)) {
                    gizmo_mode = GizmoMode::Scale;
                }
                if (input.keyDown(ow::input::Key::LeftCtrl)) {
                    if (input.keyPressed(ow::input::Key::Z)) {
                        if (input.keyDown(ow::input::Key::LeftShift)) {
                            if (undo_stack.redoCount() > 0) {
                                status = "已重做：\"" + undo_stack.redoName() + "\"";
                                undo_stack.redo();
                            }
                        } else if (undo_stack.undoCount() > 0) {
                            status = "已撤销：\"" + undo_stack.undoName() + "\"";
                            undo_stack.undo();
                        }
                    }
                }
            }
            if (!overlay->wantsMouse()) {
                // 左键空白拖拽：矩形框选（gizmo 轴命中时不启动）
                if (input.mouseButtonPressed(ow::input::MouseButton::Left) &&
                    !gizmo_dragging &&
                    !(gizmo_visible && gizmo_hovered_axis >= 0)) {
                    box_selecting = true;
                    box_select_start_ = input.mousePosition();
                }
                // 鼠标拖拽：靠近轴手柄时沿轴拖拽，否则平面拖拽（法线为相机朝向）
                if (selection.primary().has_value() &&
                    input.mouseButtonPressed(ow::input::MouseButton::Left)) {
                    if (ow::scene::Entity* entity = scene.getEntity(*selection.primary())) {
                        const ow::editor::Ray ray = mouseRay();
                        if (gizmo_visible && gizmo_hovered_axis >= 0) {
                            gizmo_dragging = true;
                            gizmo_drag_axis = gizmo_hovered_axis;
                            gizmo_axis_start_ray_ = ray;
                            gizmo_start_position_ = entity->transform().position_;
                            gizmo_start_rotation_ = entity->transform().rotation_;
                            gizmo_start_scale_ = entity->transform().scale_;
                            gizmo_drag_starts_.clear();
                            // 父子同时选中时只变换根，避免子级被父级带动后又重复平移
                            for (const auto handle : ow::editor::selectionRoots(scene, selection)) {
                                if (ow::scene::Entity* target = scene.getEntity(handle)) {
                                    gizmo_drag_starts_.push_back(GizmoDragStart{
                                        handle, target->transform().position_,
                                        target->transform().rotation_,
                                        target->transform().scale_});
                                }
                            }
                            if (gizmo_drag_starts_.empty()) {
                                gizmo_drag_starts_.push_back(GizmoDragStart{
                                    *selection.primary(), entity->transform().position_,
                                    entity->transform().rotation_,
                                    entity->transform().scale_});
                            }
                            gizmo_scale_uniform =
                                gizmo_mode == GizmoMode::Scale && gizmo_hovered_axis == 3;
                            if (gizmo_mode == GizmoMode::Rotate && gizmo_drag_axis < 3) {
                                // 旋转拖拽需要射线与「过 pivot、法线 = 当前 gizmo 轴」平面的起点交点
                                if (!ow::editor::rayPlaneIntersection(
                                        ray, gizmo_axes_[gizmo_drag_axis], gizmo_start_position_,
                                        gizmo_start_hit_)) {
                                    gizmo_dragging = false;
                                }
                            } else if (gizmo_scale_uniform) {
                                gizmo_scale_start_distance = glm::length(
                                    input.mousePosition() - gizmo_origin_screen_);
                            }
                        } else if (gizmo_mode == GizmoMode::Translate) {
                            gizmo_plane_normal_ =
                                glm::normalize(camera.target() - camera.position());
                            gizmo_plane_point_ = entity->transform().position_;
                            glm::vec3 hit(0.0f);
                            if (ow::editor::rayPlaneIntersection(
                                    ray, gizmo_plane_normal_, gizmo_plane_point_, hit)) {
                                gizmo_dragging = true;
                                gizmo_drag_axis = -1;
                                gizmo_start_hit_ = hit;
                                gizmo_start_position_ = entity->transform().position_;
                            }
                        }
                    }
                }
                if (gizmo_dragging &&
                    input.mouseButtonDown(ow::input::MouseButton::Left)) {
                    if (ow::scene::Entity* entity = scene.getEntity(*selection.primary())) {
                        if (gizmo_mode == GizmoMode::Rotate && gizmo_drag_axis >= 0) {
                            glm::vec3 hit(0.0f);
                            if (ow::editor::rayPlaneIntersection(
                                    mouseRay(), gizmo_axes_[gizmo_drag_axis],
                                    gizmo_start_position_, hit)) {
                                // 轴空间增量旋转：左乘起始四元数（轴 = 世界或实体局部）
                                const float angle = ow::editor::rotationAngleOnAxis(
                                    gizmo_axes_[gizmo_drag_axis], gizmo_start_position_,
                                    gizmo_start_hit_, hit);
                                // 多选：所有选中实体各自绕当前 gizmo 轴自转
                                for (const GizmoDragStart& start : gizmo_drag_starts_) {
                                    if (ow::scene::Entity* target =
                                            scene.getEntity(start.handle_)) {
                                        target->transform().rotation_ =
                                            glm::angleAxis(angle, gizmo_axes_[gizmo_drag_axis]) *
                                            start.rotation_;
                                    }
                                }
                            }
                        } else if (gizmo_mode == GizmoMode::Scale && gizmo_scale_uniform) {
                            const float distance = glm::length(
                                input.mousePosition() - gizmo_origin_screen_);
                            const float ratio = gizmo_scale_start_distance > 1e-3f
                                                    ? distance / gizmo_scale_start_distance
                                                    : 1.0f;
                            for (const GizmoDragStart& start : gizmo_drag_starts_) {
                                if (ow::scene::Entity* target = scene.getEntity(start.handle_)) {
                                    target->transform().scale_ =
                                        glm::max(start.scale_ * ratio, glm::vec3(0.01f));
                                }
                            }
                        } else if (gizmo_mode == GizmoMode::Scale && gizmo_drag_axis >= 0) {
                            const float delta = ow::editor::axisDragDelta(
                                gizmo_axis_start_ray_, mouseRay(), gizmo_start_position_,
                                gizmo_axes_[gizmo_drag_axis]);
                            const float factor =
                                ow::editor::scaleFactorAlongAxis(delta, 1.5f);
                            for (const GizmoDragStart& start : gizmo_drag_starts_) {
                                if (ow::scene::Entity* target = scene.getEntity(start.handle_)) {
                                    glm::vec3 scale = start.scale_;
                                    scale[gizmo_drag_axis] *= factor;
                                    target->transform().scale_ =
                                        glm::max(scale, glm::vec3(0.01f));
                                }
                            }
                        } else if (gizmo_drag_axis >= 0) {
                            const glm::vec3 axis_direction = gizmo_axes_[gizmo_drag_axis];
                            const float delta = ow::editor::axisDragDelta(
                                gizmo_axis_start_ray_, mouseRay(), gizmo_start_position_,
                                axis_direction);
                            for (const GizmoDragStart& start : gizmo_drag_starts_) {
                                if (ow::scene::Entity* target = scene.getEntity(start.handle_)) {
                                    target->transform().position_ =
                                        start.position_ + axis_direction * delta;
                                }
                            }
                        } else {
                            const ow::editor::Ray ray = mouseRay();
                            glm::vec3 hit(0.0f);
                            if (ow::editor::rayPlaneIntersection(
                                    ray, gizmo_plane_normal_, gizmo_plane_point_, hit)) {
                                for (const GizmoDragStart& start : gizmo_drag_starts_) {
                                    if (ow::scene::Entity* target =
                                            scene.getEntity(start.handle_)) {
                                        target->transform().position_ =
                                            start.position_ + (hit - gizmo_start_hit_);
                                    }
                                }
                            }
                        }
                    }
                }
                if (box_selecting &&
                    input.mouseButtonReleased(ow::input::MouseButton::Left)) {
                    box_selecting = false;
                    if (gizmo_dragging) {
                        gizmo_dragging = false;  // 同帧 gizmo 拖拽优先
                    }
                    const glm::mat4 view_projection =
                        camera.projectionMatrix() * camera.viewMatrix();
                    const glm::vec2 viewport(static_cast<float>(window.logicalWidth()),
                                             static_cast<float>(window.logicalHeight()));
                    const bool additive =
                        input.keyDown(ow::input::Key::LeftShift);
                    ow::editor::boxSelect(scene, view_projection, box_select_start_,
                                          input.mousePosition(), viewport, selection,
                                          additive);
                    status = std::format("框选选中 {} 个实体", selection.size());
                }
                if (gizmo_dragging &&
                    input.mouseButtonReleased(ow::input::MouseButton::Left)) {
                    gizmo_dragging = false;
                    gizmo_drag_axis = -1;
                    // 多选批量撤销：一次记录全部选中实体的起止变换
                    std::vector<GizmoDragStart> finals;
                    bool changed = false;
                    for (const GizmoDragStart& start : gizmo_drag_starts_) {
                        ow::scene::Entity* entity = scene.getEntity(start.handle_);
                        if (entity == nullptr) {
                            continue;
                        }
                        finals.push_back(GizmoDragStart{start.handle_, entity->transform().position_,
                                                        entity->transform().rotation_,
                                                        entity->transform().scale_});
                        const bool moved =
                            glm::length(finals.back().position_ - start.position_) > 1e-5f;
                        const bool rotated =
                            1.0f - std::abs(glm::dot(finals.back().rotation_, start.rotation_)) >
                            1e-6f;
                        const bool scaled =
                            glm::length(finals.back().scale_ - start.scale_) > 1e-5f;
                        changed = changed || moved || rotated || scaled;
                    }
                    if (changed) {
                        const std::vector<GizmoDragStart> starts = gizmo_drag_starts_;
                        const char* name = gizmo_mode == GizmoMode::Rotate
                                               ? "旋转实体"
                                               : gizmo_mode == GizmoMode::Scale ? "缩放实体"
                                                                                : "移动实体";
                        const auto restore = [&scene](const std::vector<GizmoDragStart>& values) {
                            for (const GizmoDragStart& value : values) {
                                if (ow::scene::Entity* target =
                                        scene.getEntity(value.handle_)) {
                                    target->transform().position_ = value.position_;
                                    target->transform().rotation_ = value.rotation_;
                                    target->transform().scale_ = value.scale_;
                                }
                            }
                        };
                        undo_stack.push(
                            name, [restore, starts] { restore(starts); },
                            [restore, finals] { restore(finals); });
                    }
                    gizmo_drag_starts_.clear();
                    gizmo_scale_uniform = false;
                }
            }
        }

        // gizmo 屏幕坐标与轴悬停（输入处理前更新）
        gizmo_visible = false;
        gizmo_hovered_axis = -1;
        if (selection.primary().has_value()) {
            if (ow::scene::Entity* entity = scene.getEntity(*selection.primary())) {
                const glm::mat4 view_projection =
                    camera.projectionMatrix() * camera.viewMatrix();
                const glm::vec2 viewport(static_cast<float>(window.logicalWidth()),
                                         static_cast<float>(window.logicalHeight()));
                const glm::vec3 position = entity->transform().position_;
                glm::vec2 origin_screen(0.0f);
                if (ow::editor::projectToViewport(view_projection, position, viewport,
                                                  origin_screen)) {
                    bool axes_ok = true;
                    for (int axis = 0; axis < 3; ++axis) {
                        if (!ow::editor::projectToViewport(
                                view_projection, position + gizmo_axes_[axis] * 1.5f, viewport,
                                gizmo_axis_screens_[axis])) {
                            axes_ok = false;
                        }
                    }
                    if (axes_ok) {
                        gizmo_origin_screen_ = origin_screen;
                        gizmo_visible = true;
                        if (!overlay || !overlay->wantsMouse()) {
                            if (gizmo_mode == GizmoMode::Rotate) {
                                // 旋转：鼠标到三个圆环屏幕折线的最近距离
                                float best = 10.0f;
                                gizmo_hovered_axis = -1;
                                for (int axis = 0; axis < 3; ++axis) {
                                    const float distance = ow::editor::distanceToRotationRing(
                                        input.mousePosition(), view_projection, position,
                                        gizmo_axes_[axis], 1.5f, viewport, 64);
                                    if (distance < best) {
                                        best = distance;
                                        gizmo_hovered_axis = axis;
                                    }
                                }
                            } else {
                                gizmo_hovered_axis = ow::editor::pickAxis(
                                    input.mousePosition(), origin_screen, gizmo_axis_screens_,
                                    12.0f);
                                // 缩放模式：中心方块（均匀缩放）优先
                                if (gizmo_mode == GizmoMode::Scale) {
                                    const glm::vec2 to_center =
                                        input.mousePosition() - origin_screen;
                                    if (glm::length(to_center) < 10.0f) {
                                        gizmo_hovered_axis = 3;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        const auto now = std::chrono::steady_clock::now();
        const float delta_seconds =
            std::clamp(std::chrono::duration<float>(now - last_time).count(), 0.0f, 0.1f);
        last_time = now;
        (void)delta_seconds;

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        renderer.renderShadow(device->commandList(), scene, camera);
        renderer.prepareClusterCulling(device->commandList(), scene, camera);
        device->beginSwapchainPass();
        if (overlay) {
            overlay->beginFrame();
        }
        const ow::gfx::RendererStats stats =
            renderer.render(device->commandList(), device->extent(), scene, camera);
        if (overlay) {
            const float elapsed = std::chrono::duration<float>(now - fps_window).count();
            overlay->setStats({.fps_ = elapsed > 0.0f ? frames_since_log / elapsed : 0.0f,
                               .frame_ms_ = delta_seconds * 1000.0f,
                               .draw_calls_ = stats.draw_calls_,
                               .entity_count_ = static_cast<std::uint32_t>(scene.entityCount())});
            overlay->endFrame(device->commandList());
        }
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        ++frames_since_log;
        const float elapsed = std::chrono::duration<float>(now - fps_window).count();
        if (elapsed >= 2.0f) {
            OW_LOG_INFO("FPS {:.1f} | 实体 {} | draw call {}", frames_since_log / elapsed,
                        scene.entityCount(), stats.draw_calls_);
            fps_window = now;
            frames_since_log = 0;
        }
        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    overlay.reset();
    device->waitIdle();
    return 0;
}
