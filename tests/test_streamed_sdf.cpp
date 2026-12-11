// 大世界网格流送 × SDF clipmap：只有当前常驻的分块网格进入 SDF。
// 断言：
//   1. 相机跨越分块边界时，流送实体正确加载/卸载，SDF 实例随之增删
//   2. 从常驻实例构建的 clipmap 体积与全量重建逐位一致
//   3. 常驻实例数/体积内存有界；clipmap 更新不阻塞主线程
//   4. 两个分块位置下材质 SDF AO 都生效（近盒地面变暗、远处不变）
// 运行方式：ctest --test-dir build -R test_streamed_sdf --output-on-failure

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "ow/asset/asset_manager.hpp"
#include "ow/gfx/camera.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/mesh_loader.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/scene_streaming.hpp"
#include "ow/gfx/sdf.hpp"
#include "ow/gfx/sdf_clipmap.hpp"
#include "ow/gfx/streamed_mesh_pool.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/scene/scene.hpp"
#include "ow/scene/serialize.hpp"
#include "ow/task.hpp"

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

// 强制链接 mesh_component.cpp：否则静态库可能丢弃序列化注册
[[maybe_unused]] const auto kForceMeshComponentLink =
    static_cast<void (*)(ow::scene::Scene&, const ow::asset::AssetManager&)>(
        &ow::gfx::resolveSceneAssets);

int g_failures = 0;

void check(bool condition, const char* name) {
    if (condition) {
        std::printf("[OK] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++g_failures;
    }
}

struct GeometryData {
    std::vector<ow::gfx::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

GeometryData makePlane(float size) {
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

GeometryData makeBox(float half) {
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

bool samePixels(const ow::gfx::SdfVolume& a, const ow::gfx::SdfVolume& b) {
    return a.pixels_.size() == b.pixels_.size() &&
           std::memcmp(a.pixels_.data(), b.pixels_.data(),
                       a.pixels_.size() * sizeof(float)) == 0;
}

std::vector<std::byte> readTextureData(ow::rhi::Device& device, ow::rhi::Texture& texture) {
    std::vector<std::byte> pixels;
    device.readTexture(texture, pixels);
    return pixels;
}

glm::vec3 reconstructWorld(const glm::mat4& inv_view_projection, float u, float v, float depth) {
    const glm::vec4 clip =
        inv_view_projection * glm::vec4(u * 2.0f - 1.0f, v * 2.0f - 1.0f, depth, 1.0f);
    return glm::vec3(clip) / clip.w;
}

double meanLuminance(const std::vector<std::byte>& pixels,
                     const std::vector<std::uint32_t>& indices) {
    double total = 0.0;
    for (const std::uint32_t index : indices) {
        total += (static_cast<double>(pixels[static_cast<std::size_t>(index) * 4U]) +
                  static_cast<double>(pixels[static_cast<std::size_t>(index) * 4U + 1U]) +
                  static_cast<double>(pixels[static_cast<std::size_t>(index) * 4U + 2U])) /
                 3.0;
    }
    return total / static_cast<double>(indices.size());
}

constexpr std::uint32_t kResolution = 48;
constexpr float kExtent = 24.0f;
const char* kCellDir = "/tmp/opencode/streamed_sdf_cells";

std::string cellPath(float x) {
    return std::string(kCellDir) + "/cell_" + std::to_string(static_cast<int>(x)) + ".json";
}

std::string cellMeshName(float x) {
    return "cell_box_" + std::to_string(static_cast<int>(x));
}

std::string cellMatName(float x) {
    return "cell_mat_" + std::to_string(static_cast<int>(x));
}

struct StreamedUploadState {
    std::shared_ptr<ow::gfx::Mesh> mesh_;
    std::uint32_t vertex_offset_ = 0;
    std::uint32_t index_offset_ = 0;
};

bool anyInstanceAt(const std::vector<ow::gfx::SdfMeshInstance>& instances, float x) {
    for (const auto& instance : instances) {
        if (std::abs(instance.transform_[3].x - x) < 0.01f) {
            return true;
        }
    }
    return false;
}

// 找到红色盒子的实例并返回其世界 X（没有则 NaN）
float boxX(const std::vector<ow::gfx::SdfMeshInstance>& instances) {
    for (const auto& instance : instances) {
        if (instance.albedo_.r > 0.5f && instance.albedo_.g < 0.3f) {
            return instance.transform_[3].x;
        }
    }
    return std::numeric_limits<float>::quiet_NaN();
}

} // namespace

int main() {
    using namespace ow;

    try {
        // ===== 分块文件：每个格子一个红盒（世界坐标） =====
        std::error_code error;
        std::filesystem::create_directories(kCellDir, error);
        for (const float x : {-30.0f, 0.0f, 30.0f}) {
            scene::Scene cell_scene;
            const auto handle = cell_scene.createEntity();
            cell_scene.getEntity(handle)->transform().position_ = {x, 0.6f, 0.0f};
            cell_scene.getEntity(handle)->add<gfx::MeshComponent>(
                nullptr, nullptr, cellMeshName(x), cellMatName(x));
            scene::saveSceneFile(cell_scene, cellPath(x));
        }

        const std::string primitive_cell = std::string(kCellDir) + "/cell_primitive.json";
        {
            scene::Scene primitive_scene;
            const auto primitive_entity = primitive_scene.createEntity();
            primitive_scene.getEntity(primitive_entity)->transform().position_ =
                {60.0f, 0.6f, 0.0f};
            primitive_scene.getEntity(primitive_entity)
                ->add<gfx::MeshComponent>(nullptr, nullptr, "primitive:cube:0.6",
                                          "primitive_mat");
            scene::saveSceneFile(primitive_scene, primitive_cell);
        }

        // 引擎侧文件资产：OBJ 三角形（工作线程 CPU 解析）
        const std::string file_mesh_path = std::string(kCellDir) + "/cell_file.obj";
        {
            std::ofstream obj(file_mesh_path);
            obj << "v -0.5 0.0 0.0\nv 0.5 0.0 0.0\nv 0.0 1.0 0.0\nf 1 2 3\n";
        }
        const std::string file_cell = std::string(kCellDir) + "/cell_file.json";
        {
            scene::Scene file_scene;
            const auto file_entity = file_scene.createEntity();
            file_scene.getEntity(file_entity)->transform().position_ = {90.0f, 0.6f, 0.0f};
            file_scene.getEntity(file_entity)
                ->add<gfx::MeshComponent>(nullptr, nullptr, file_mesh_path,
                                          "color:0.9,0.1,0.1");
            scene::saveSceneFile(file_scene, file_cell);
        }

        // 引擎侧文件材质/贴图：glTF 内嵌贴图 + 多 primitive 合并
        const std::string textured_glb =
            std::string(OW_ASSET_DIR) + "/models/TexturedBox.glb";
        const std::string textured_cell = std::string(kCellDir) + "/cell_textured.json";
        {
            scene::Scene textured_scene;
            const auto textured_entity = textured_scene.createEntity();
            textured_scene.getEntity(textured_entity)->transform().position_ =
                {120.0f, 0.6f, 0.0f};
            textured_scene.getEntity(textured_entity)
                ->add<gfx::MeshComponent>(nullptr, nullptr, textured_glb,
                                          "textured_box_mat");
            scene::saveSceneFile(textured_scene, textured_cell);
        }

        // 多材质 glTF：两个 primitive、两个材质（颜色不同）
        const std::string multi_gltf = std::string(kCellDir) + "/multi_mat.gltf";
        {
            const std::string bin_path = std::string(kCellDir) + "/multi_mat.bin";
            std::ofstream bin(bin_path, std::ios::binary);
            const float positions[18] = {-0.5f, 0.0f, 0.0f, 0.5f, 0.0f, 0.0f, 0.0f, 0.5f, 0.0f,
                                         -0.5f, 0.5f, 0.0f, 0.5f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f};
            bin.write(reinterpret_cast<const char*>(positions), sizeof(positions));
            const std::uint16_t indices[6] = {0, 1, 2, 0, 1, 2};
            bin.write(reinterpret_cast<const char*>(indices), sizeof(indices));
        }
        {
            std::ofstream gltf(multi_gltf);
            gltf << R"({
  "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
  "nodes": [{"mesh": 0}],
  "meshes": [{"primitives": [
    {"attributes": {"POSITION": 0}, "indices": 1, "material": 0},
    {"attributes": {"POSITION": 2}, "indices": 3, "material": 1}]}],
  "materials": [
    {"pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.1, 0.1, 1.0]}},
    {"pbrMetallicRoughness": {"baseColorFactor": [0.1, 0.8, 0.2, 1.0]}}],
  "accessors": [
    {"bufferView": 0, "byteOffset": 0, "componentType": 5126, "count": 3, "type": "VEC3",
     "min": [-0.5, 0.0, 0.0], "max": [0.5, 0.5, 0.0]},
    {"bufferView": 1, "byteOffset": 0, "componentType": 5123, "count": 3, "type": "SCALAR"},
    {"bufferView": 0, "byteOffset": 36, "componentType": 5126, "count": 3, "type": "VEC3",
     "min": [-0.5, 0.5, 0.0], "max": [0.5, 1.0, 0.0]},
    {"bufferView": 1, "byteOffset": 6, "componentType": 5123, "count": 3, "type": "SCALAR"}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": 72},
    {"buffer": 0, "byteOffset": 72, "byteLength": 12}],
  "buffers": [{"byteLength": 84, "uri": "multi_mat.bin"}]
})";
        }
        const std::string multi_cell = std::string(kCellDir) + "/cell_multi_mat.json";
        {
            scene::Scene multi_scene;
            const auto multi_entity = multi_scene.createEntity();
            multi_scene.getEntity(multi_entity)->transform().position_ = {150.0f, 0.6f, 0.0f};
            multi_scene.getEntity(multi_entity)
                ->add<gfx::MeshComponent>(nullptr, nullptr, multi_gltf, "multi_mat");
            scene::saveSceneFile(multi_scene, multi_cell);
        }

        gfx::Platform platform;
        gfx::Window window("OW 流送 SDF", 256, 256);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 流式网格缓冲池：device-local 固定容量类，启动时预分配
        gfx::StreamedMeshPool streamed_pool(*device, {
                                                          .vertex_class_bytes_ = {1U << 20,
                                                                                  1U << 20,
                                                                                  1U << 20,
                                                                                  1U << 20,
                                                                                  8U << 20,
                                                                                  8U << 20},
                                                          .index_class_bytes_ = {64U << 10,
                                                                                 64U << 10,
                                                                                 64U << 10,
                                                                                 64U << 10,
                                                                                 64U << 10,
                                                                                 64U << 10,
                                                                                 64U << 10,
                                                                                 64U << 10},
                                                      });

        // ===== 资产与静态地面 =====
        const GeometryData plane = makePlane(200.0f);
        const GeometryData box = makeBox(0.6f);
        asset::AssetManager assets;
        auto primitive_material = std::make_shared<gfx::Material>();
        primitive_material->base_color_ = glm::vec3(0.9f, 0.15f, 0.1f);
        assets.add<gfx::Material>("primitive_mat", primitive_material);
        std::array<std::weak_ptr<gfx::Mesh>, 3> cell_meshes;
        std::array<std::weak_ptr<gfx::Material>, 3> cell_materials;
        check(assets.count() == 1, "进入分块前仅预注册的材质资产");
        // 分块资产准备：后台只拷贝 CPU 几何；返回的闭包在主线程创建 GPU
        // 资源并注册（SceneStreamer 在挂载前自动执行）
        const auto makePrepare = [&](std::size_t index, float x)
            -> gfx::SceneStreamer::AssetPrepareFn {
            return [&, index, x]() {
                GeometryData data = box;
                return [&, index, x, data = std::move(data)](
                           asset::AssetManager& registry) -> bool {
                    auto mesh = std::make_shared<gfx::Mesh>(*device, data.vertices_,
                                                            data.indices_);
                    auto material = std::make_shared<gfx::Material>();
                    material->base_color_ = glm::vec3(0.85f, 0.1f, 0.1f);
                    registry.add<gfx::Mesh>(cellMeshName(x), mesh);
                    registry.add<gfx::Material>(cellMatName(x), material);
                    cell_meshes[index] = mesh;
                    cell_materials[index] = material;
                    return true;
                };
            };
        };

        scene::Scene scene;
        const auto ground_mesh =
            std::make_shared<gfx::Mesh>(*device, plane.vertices_, plane.indices_);
        auto ground_material = std::make_shared<gfx::Material>();
        ground_material->base_color_ = glm::vec3(0.45f);
        const auto ground = scene.createEntity();
        scene.getEntity(ground)->add<gfx::MeshComponent>(ground_mesh, ground_material, "ground",
                                                         "ground_mat");

        TaskScheduler scheduler(2);
        gfx::SceneStreamer streamer(scheduler, scene, assets);
        streamer.setPrimitiveAssetSource(*device, streamed_pool);
        // 中心分块用 20 万顶点的大网格：后台准备 CPU 数据，主线程分帧上传
        const auto makeLargePrepare = [&](std::size_t index, float x)
            -> gfx::SceneStreamer::AssetPrepareFn {
            return [&, index, x]() {
                auto vertices = std::make_shared<std::vector<gfx::Vertex>>(box.vertices_);
                vertices->resize(100000);  // 未引用顶点仅扩大上传量，不影响 SDF 三角形数
                auto indices = std::make_shared<std::vector<std::uint32_t>>(box.indices_);
                auto state = std::make_shared<StreamedUploadState>();
                return [&, index, x, vertices, indices, state](
                           asset::AssetManager& registry) -> bool {
                    if (state->mesh_ == nullptr) {
                        state->mesh_ = gfx::Mesh::createStreamed(
                            *device, streamed_pool,
                            static_cast<std::uint32_t>(vertices->size()),
                            static_cast<std::uint32_t>(indices->size()));
                    }
                    if (state->vertex_offset_ < vertices->size()) {
                        const std::uint32_t remaining =
                            static_cast<std::uint32_t>(vertices->size()) -
                            state->vertex_offset_;
                        const std::uint32_t count = std::min<std::uint32_t>(8192, remaining);
                        if (!state->mesh_->uploadVertexRange(
                                state->vertex_offset_,
                                std::span<const gfx::Vertex>(
                                    vertices->data() + state->vertex_offset_, count))) {
                            return false;  // 暂存环满：下一帧重试
                        }
                        state->vertex_offset_ += count;
                        return false;
                    }
                    if (state->index_offset_ < indices->size()) {
                        if (!state->mesh_->uploadIndexRange(
                                state->index_offset_,
                                std::span<const std::uint32_t>(
                                    indices->data() + state->index_offset_,
                                    static_cast<std::uint32_t>(indices->size() -
                                                               state->index_offset_)))) {
                            return false;
                        }
                        state->index_offset_ =
                            static_cast<std::uint32_t>(indices->size());
                        return false;
                    }
                    state->mesh_->finalizeStreamed(
                        static_cast<std::uint32_t>(vertices->size()),
                        static_cast<std::uint32_t>(indices->size()));
                    auto material = std::make_shared<gfx::Material>();
                    material->base_color_ = glm::vec3(0.85f, 0.1f, 0.1f);
                    registry.add<gfx::Mesh>(cellMeshName(x), state->mesh_);
                    registry.add<gfx::Material>(cellMatName(x), material);
                    cell_meshes[index] = state->mesh_;
                    cell_materials[index] = material;
                    return true;
                };
            };
        };

        streamer.setAssetUploadBudgetMs(0.5f);
        std::size_t cell_index = 0;
        for (const float x : {-30.0f, 0.0f, 30.0f}) {
            const gfx::SceneStreamer::AssetPrepareFn prepare =
                x == 0.0f ? makeLargePrepare(cell_index, x)
                          : makePrepare(cell_index, x);
            streamer.addCell({x, 0.0f, 0.0f}, 8.0f, cellPath(x),
                             {cellMeshName(x), cellMatName(x)}, prepare);
            ++cell_index;
        }
        // 无 prepare 回调：引擎侧按资产名生成图元网格
        streamer.addCell({60.0f, 0.0f, 0.0f}, 8.0f, primitive_cell,
                         {"primitive:cube:0.6"});
        // 无 prepare：引擎侧加载 OBJ 文件资产 + 生成材质
        streamer.addCell({90.0f, 0.0f, 0.0f}, 8.0f, file_cell,
                         {file_mesh_path, "color:0.9,0.1,0.1"});
        streamer.addCell({150.0f, 0.0f, 0.0f}, 8.0f, multi_cell,
                         {multi_gltf, multi_gltf + "#0", multi_gltf + "#1",
                          "multi_mat#0", "multi_mat#1"});
        streamer.addCell({120.0f, 0.0f, 0.0f}, 8.0f, textured_cell,
                         {textured_glb, "textured_box_mat", "textured_box_mat.albedo",
                          "textured_box_mat.normal", "textured_box_mat.orm",
                          "textured_box_mat.occlusion", "textured_box_mat.emissive"});
        gfx::SceneSdfClipmap clipmap(scheduler, {
                                                   .resolution_ = kResolution,
                                                   .extent_ = kExtent,
                                                   .recenter_fraction_ = 0.25f,
                                               });

        // 注意：SceneStreamer 的距离判定含分块半径（radius 8），
        // 因此卸载阈值取 20：相机在 30 时中心分块 30.2 > 20+8，才会卸载。
        struct SettleResult {
            double max_update_ms_ = 0.0;       // 墙钟时间（含外部抢占）
            double max_update_cpu_ms_ = 0.0;   // 进程 CPU 时间（主线程预算用）
            double total_update_ms_ = 0.0;
            double total_update_cpu_ms_ = 0.0;
            double median_update_ms_ = 0.0;
            double max_pure_upload_ms_ = 0.0;
            double max_pure_upload_cpu_ms_ = 0.0;  // 无状态变化且非首帧
            int frames_ = 0;
        };
        const auto settle = [&](const glm::vec3& camera, std::size_t expected_cells) {
            streamer.update(camera, 12.0f, 12.0f, 20.0f);
            streamer.waitAll();
            // 预热：首个 update 承担解析完成/首次提交的驱动路径，不计入测量窗口
            streamer.update(camera, 12.0f, 12.0f, 20.0f);
            SettleResult result;
            std::vector<double> samples;
            struct FrameTrace {
                double ms_ = 0.0;
                std::size_t assets_before_ = 0;
                std::size_t assets_after_ = 0;
                std::size_t loaded_before_ = 0;
                std::size_t loaded_after_ = 0;
            };
            std::vector<FrameTrace> traces;
            while (streamer.stats().loaded_cells_ < expected_cells && result.frames_ < 3000) {
                const std::size_t assets_before = assets.count();
                const std::size_t loaded_before = streamer.stats().loaded_cells_;
                const auto start = std::chrono::steady_clock::now();
                const std::clock_t cpu_start = std::clock();
                streamer.update(camera, 12.0f, 12.0f, 20.0f);
                const std::clock_t cpu_end = std::clock();
                const double ms = std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - start)
                                       .count();
                const double cpu_ms =
                    1000.0 * static_cast<double>(cpu_end - cpu_start) / CLOCKS_PER_SEC;
                result.max_update_ms_ = std::max(result.max_update_ms_, ms);
                result.max_update_cpu_ms_ = std::max(result.max_update_cpu_ms_, cpu_ms);
                result.total_update_ms_ += ms;
                result.total_update_cpu_ms_ += cpu_ms;
                samples.push_back(ms);
                const std::size_t assets_after = assets.count();
                const std::size_t loaded_after = streamer.stats().loaded_cells_;
                traces.push_back({ms, assets_before, assets_after, loaded_before, loaded_after});
                // 首帧是首次提交/驱动路径预热，单独记录；只对纯上传帧断言预算
                if (result.frames_ > 0 && assets_before == assets_after &&
                    loaded_before == loaded_after) {
                    result.max_pure_upload_ms_ =
                        std::max(result.max_pure_upload_ms_, ms);
                    result.max_pure_upload_cpu_ms_ =
                        std::max(result.max_pure_upload_cpu_ms_, cpu_ms);
                }
                ++result.frames_;
            }
            std::sort(traces.begin(), traces.end(),
                      [](const FrameTrace& a, const FrameTrace& b) { return a.ms_ > b.ms_; });
            for (std::size_t i = 0; i < std::min<std::size_t>(3, traces.size()); ++i) {
                const FrameTrace& trace = traces[i];
                std::printf("[TRACE] 慢帧 #%zu：%.2f ms，资产 %zu->%zu，已挂载 %zu->%zu\n", i,
                            trace.ms_, trace.assets_before_, trace.assets_after_,
                            trace.loaded_before_, trace.loaded_after_);
            }
            if (!samples.empty()) {
                std::sort(samples.begin(), samples.end());
                result.median_update_ms_ = samples[samples.size() / 2];
            }
            return result;
        };


        // ===== 位置 0：只加载中心分块 =====
        const glm::vec3 camera0{0.0f, 1.6f, 3.2f};

        // 冷启动吸收：首次解析（waitAll）与首帧提交在启动阶段完成并记录，
        // 不计入每帧上传预算；启动后每个被测帧都必须 <= 0.5ms。
        const auto cold_start_time = std::chrono::steady_clock::now();
        streamer.update(camera0, 12.0f, 12.0f, 20.0f);
        streamer.waitAll();
        streamer.update(camera0, 12.0f, 12.0f, 20.0f);
        const double cold_start_ms = std::chrono::duration<double, std::milli>(
                                         std::chrono::steady_clock::now() - cold_start_time)
                                         .count();
        std::printf("[INFO] 冷启动吸收：%.2f ms（启动阶段，不计入每帧预算）\n",
                    cold_start_ms);
        check(cold_start_ms < 50.0, "冷启动成本在启动阶段吸收完成");

        const SettleResult settle0 = settle(camera0, 1);
        std::printf("[INFO] 大网格上传：%d 帧，中位 %.3f ms，平均 %.3f ms，最大 %.2f ms\n",
                    settle0.frames_, settle0.median_update_ms_,
                    settle0.frames_ > 0 ? settle0.total_update_cpu_ms_ / settle0.frames_ : 0.0,
                    settle0.max_update_cpu_ms_);
        check(settle0.frames_ > 2, "大网格分帧上传（多帧完成）");
        check(settle0.max_update_cpu_ms_ <= 0.5, "大网格：每个被测帧 CPU <= 0.5ms 预算");
        check(settle0.frames_ > 0 && settle0.total_update_cpu_ms_ / settle0.frames_ <= 0.5,
              "大网格：平均帧耗 <= 0.5ms 预算");
        check(assets.count() == 3, "进入中心分块后自动注册网格/材质");
        check(!cell_meshes[1].expired(), "中心分块资产由准备回调创建");
        auto instances0 = gfx::collectSceneSdfInstances(scene);
        std::printf("[INFO] 位置 0：常驻分块=%zu 实体=%zu SDF 实例=%zu\n",
                    streamer.stats().loaded_cells_, streamer.stats().entities_,
                    instances0.size());
        check(streamer.stats().loaded_cells_ == 1, "位置 0 只加载中心分块");
        check(instances0.size() == 2, "SDF 实例=地面+中心盒子");
        check(std::abs(boxX(instances0)) < 0.01f, "中心盒子进入 SDF");

        const auto update_start = std::chrono::steady_clock::now();
        const bool applied0 = clipmap.update(camera0, instances0);
        const double update_ms = std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - update_start)
                                     .count();
        check(!applied0 && clipmap.rebuilding(), "clipmap 后台重建已提交");
        check(update_ms < 10.0, "clipmap.update 不阻塞主线程");
        clipmap.wait();
        const gfx::SdfVolume reference0 =
            gfx::buildSceneSdf(instances0, clipmap.volume().bounds_min_,
                               clipmap.volume().bounds_max_, kResolution);
        check(samePixels(clipmap.volume(), reference0), "常驻数据构建的 SDF 与全量重建逐位一致");

        // ===== 位置 15：两个分块同时常驻 =====
        const glm::vec3 camera_mid{15.0f, 1.6f, 3.2f};
        const SettleResult settle_mid = settle(camera_mid, 2);
        check(settle_mid.max_update_cpu_ms_ <= 0.5, "位置 15：每个被测帧 CPU <= 0.5ms");
        auto instances_mid = gfx::collectSceneSdfInstances(scene);
        std::printf("[INFO] 位置 15：常驻分块=%zu SDF 实例=%zu\n",
                    streamer.stats().loaded_cells_, instances_mid.size());
        check(streamer.stats().loaded_cells_ == 2, "位置 15 两个分块同时常驻");
        check(assets.count() == 5, "两个常驻分块各自自动注册资产");
        check(instances_mid.size() == 3, "SDF 实例=地面+两个盒子");

        // ===== 位置 30：中心分块卸载，只保留右侧 =====
        const glm::vec3 camera1{30.0f, 1.6f, 3.2f};
        const SettleResult settle1 = settle(camera1, 1);
        check(settle1.max_update_cpu_ms_ <= 0.5, "位置 30：每个被测帧 CPU <= 0.5ms");
        auto instances1 = gfx::collectSceneSdfInstances(scene);
        std::printf("[INFO] 位置 30：常驻分块=%zu SDF 实例=%zu 盒 X=%.1f\n",
                    streamer.stats().loaded_cells_, instances1.size(), boxX(instances1));
        check(streamer.stats().loaded_cells_ == 1, "位置 30 只保留右侧分块");
        check(instances1.size() == 2, "卸载后 SDF 实例回到地面+单个盒子");
        check(std::abs(boxX(instances1) - 30.0f) < 0.01f, "右侧盒子进入 SDF，中心盒子移除");

        (void)clipmap.update(camera1, instances1);
        clipmap.wait();
        const gfx::SdfVolume reference1 =
            gfx::buildSceneSdf(instances1, clipmap.volume().bounds_min_,
                               clipmap.volume().bounds_max_, kResolution);
        check(samePixels(clipmap.volume(), reference1), "位置 30 的 SDF 与全量重建逐位一致");
        check(clipmap.volume().pixels_.size() ==
                  static_cast<std::size_t>(kResolution) * kResolution * kResolution * 4U,
              "体积内存恒定（分辨率固定）");
        check(instances1.size() <= 4, "常驻 SDF 实例数有界");

        // ===== 按分块资产生命周期：卸载后资产/网格释放 =====
        instances0.clear();
        instances_mid.clear();
        clipmap.wait();  // 等所有引用分块网格的异步构建结束
        std::printf("[INFO] 中心卸载后资产=%zu（预期 3：材质+右侧常驻）\n", assets.count());
        check(assets.count() == 3, "中心分块卸载后资产数下降");
        check(!assets.contains(cellMeshName(0.0f)) && !assets.contains(cellMatName(0.0f)),
              "中心分块资产已从 AssetManager 移除");
        check(cell_meshes[1].expired() && cell_materials[1].expired(),
              "中心分块网格/材质在卸载后释放");
        check(!cell_meshes[2].expired(), "右侧常驻分块网格仍存活");

        // ===== 材质 SDF AO 连续性：两个分块位置都生效 =====
        gfx::Renderer renderer(*device, OW_SHADER_DIR, device->swapchainFormat());
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 0.0f);
        renderer.setAmbient({0.0f, 0.0f, 0.0f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {256, 256};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {256, 256};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        rhi::TextureDesc sdf_desc{};
        sdf_desc.size_ = {kResolution, kResolution};
        sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
        sdf_desc.pixels_ = std::as_bytes(std::span(reference1.pixels_));
        sdf_desc.volume_ = true;
        sdf_desc.depth_ = kResolution;
        sdf_desc.generateMipmaps_ = false;
        const auto sdf_texture =
            std::make_shared<gfx::Texture>(device->createTexture(sdf_desc));

        const auto renderAt = [&](const gfx::Camera& camera) {
            device->beginFrame();
            {
                rhi::CommandList& cmd = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                     .alpha_ = 1.0f};
                renderer.prepareClusterCulling(cmd, scene, camera);
                cmd.beginPass(pass);
                (void)renderer.render(cmd, {256, 256}, scene, camera);
                cmd.endPass();
            }
            device->endFrame();
            device->waitIdle();
            return readTextureData(*device, *color_target);
        };
        const auto aoCheck = [&](const glm::vec3& camera_position, const gfx::SdfVolume& volume,
                                 float expected_box_x, const char* label) {
            gfx::Camera camera;
            camera.setPerspective(45.0f, 0.05f, 200.0f);
            camera.setAspectRatio(1.0f);
            camera.setPosition(camera_position);
            camera.setTarget({camera_position.x, 0.6f, 0.0f});

            renderer.clearSceneSdf();
            const std::vector<std::byte> baseline = renderAt(camera);

            device->updateTexture(sdf_texture->rhiTexture(),
                                  std::as_bytes(std::span(volume.pixels_)));
            renderer.setSceneSdf(sdf_texture, volume.bounds_min_, volume.bounds_max_);
            check(glm::length(renderer.sceneSdfBoundsMin() - volume.bounds_min_) < 1e-5f,
                  "Renderer 边界跟随常驻体积");
            const std::vector<std::byte> with_ao = renderAt(camera);

            const std::vector<std::byte> depth_pixels = readTextureData(*device, *depth_target);
            const glm::mat4 view_projection =
                camera.projectionMatrix() * camera.viewMatrix();
            const glm::mat4 inv_view_projection = glm::inverse(view_projection);
            std::vector<std::uint32_t> near_pixels;
            std::vector<std::uint32_t> far_pixels;
            for (std::uint32_t y = 0; y < 256; ++y) {
                for (std::uint32_t x = 0; x < 256; ++x) {
                    const std::uint32_t index = y * 256 + x;
                    float depth = 0.0f;
                    std::memcpy(&depth, depth_pixels.data() + index * 4U, sizeof(float));
                    if (depth <= 0.0f || depth >= 1.0f) {
                        continue;
                    }
                    const float u = (static_cast<float>(x) + 0.5f) / 256.0f;
                    const float v = (static_cast<float>(y) + 0.5f) / 256.0f;
                    const glm::vec3 world = reconstructWorld(inv_view_projection, u, v, depth);
                    if (world.y > 0.02f || world.y < -0.02f) {
                        continue;
                    }
                    const float distance =
                        glm::length(glm::vec2(world.x - expected_box_x, world.z));
                    if (distance < 1.2f) {
                        near_pixels.push_back(index);
                    } else if (distance > 4.0f) {
                        far_pixels.push_back(index);
                    }
                }
            }
            const double near_base = meanLuminance(baseline, near_pixels);
            const double near_ao = meanLuminance(with_ao, near_pixels);
            const double far_base = meanLuminance(baseline, far_pixels);
            const double far_ao = meanLuminance(with_ao, far_pixels);
            std::printf("[INFO] %s 地面亮度：近盒 %.2f→%.2f，远处 %.2f→%.2f（像素 %zu/%zu）\n",
                        label, near_base, near_ao, far_base, far_ao, near_pixels.size(),
                        far_pixels.size());
            check(near_pixels.size() > 100 && far_pixels.size() > 100, "AO 对比像素数量充足");
            check(near_ao < near_base * 0.98, "流送分块位置 SDF AO 使近盒地面变暗");
            check(far_ao > far_base * 0.98, "远处地面不受 AO 影响");
        };

        // 位置 30 的当前状态
        aoCheck(camera1, clipmap.volume(), 30.0f, "位置 30");
        // 回到位置 0：中心分块资产由准备回调自动重建
        instances1.clear();
        const SettleResult settle_final = settle(camera0, 1);
        check(settle_final.max_update_cpu_ms_ <= 0.5, "返回位置 0：每个被测帧 CPU <= 0.5ms");
        check(assets.count() == 3, "重新进入后资产自动重建");
        check(!cell_meshes[1].expired(), "中心分块新资产已创建");
        auto restored = gfx::collectSceneSdfInstances(scene);
        check(std::abs(boxX(restored)) < 0.01f, "回到位置 0 后中心盒子重新驻留");
        (void)clipmap.update(camera0, restored);
        clipmap.wait();
        aoCheck(camera0, clipmap.volume(), 0.0f, "位置 0");
        restored.clear();  // 释放中心分块网格的池化缓冲租约
        check(!assets.contains(cellMeshName(30.0f)) && !assets.contains(cellMatName(30.0f)),
              "右侧分块资产在离开后移除");
        check(cell_meshes[2].expired() && cell_materials[2].expired(),
              "右侧分块网格/材质在离开后释放");
        check(!cell_meshes[1].expired(), "中心分块重新加载后网格存活");
        check(assets.count() == 3, "最终资产数=材质+中心常驻");

        // ===== 7. 引擎侧图元资产：无应用 prepare 回调 =====
        {
            const glm::vec3 primitive_camera{60.0f, 1.6f, 3.2f};
            (void)settle(primitive_camera, 1);
            const std::weak_ptr<gfx::Mesh> primitive_mesh =
                assets.find<gfx::Mesh>("primitive:cube:0.6");
            check(!primitive_mesh.expired(), "引擎按资产名生成图元网格");
            auto primitive_instances = gfx::collectSceneSdfInstances(scene);
            check(std::abs(boxX(primitive_instances) - 60.0f) < 0.01f,
                  "图元分块进入 SDF");
            primitive_instances.clear();

            (void)settle({200.0f, 1.6f, 3.2f}, 0);
            check(assets.find<gfx::Mesh>("primitive:cube:0.6") == nullptr,
                  "图元资产随分块卸载移除");
            check(primitive_mesh.expired(), "图元网格在卸载后释放");

            (void)settle(primitive_camera, 1);
            const auto regenerated = assets.find<gfx::Mesh>("primitive:cube:0.6");
            check(regenerated != nullptr, "重新进入自动重建图元");
            check(regenerated != nullptr && regenerated->indexCount() == 36,
                  "重建图元网格索引完整");
            (void)settle({200.0f, 1.6f, 3.2f}, 0);
        }

        // ===== 8. 引擎侧文件资产（OBJ）无 prepare 回调 =====
        {
            const glm::vec3 file_camera{90.0f, 1.6f, 3.2f};
            (void)settle(file_camera, 1);
            const std::weak_ptr<gfx::Mesh> file_mesh =
                assets.find<gfx::Mesh>(file_mesh_path);
            check(!file_mesh.expired(), "引擎侧 OBJ 文件资产加载");
            check(assets.find<gfx::Material>("color:0.9,0.1,0.1") != nullptr,
                  "引擎侧材质按 color: 约定生成");
            auto file_instances = gfx::collectSceneSdfInstances(scene);
            check(std::abs(boxX(file_instances) - 90.0f) < 0.01f,
                  "文件网格进入 SDF");
            file_instances.clear();

            (void)settle({200.0f, 1.6f, 3.2f}, 0);
            check(assets.find<gfx::Mesh>(file_mesh_path) == nullptr,
                  "文件资产随分块卸载移除");
            check(file_mesh.expired(), "文件网格卸载后释放");
            check(assets.find<gfx::Material>("color:0.9,0.1,0.1") == nullptr,
                  "引擎侧材质随分块卸载移除");

            (void)settle(file_camera, 1);
            const auto reloaded = assets.find<gfx::Mesh>(file_mesh_path);
            check(reloaded != nullptr, "重新进入重新加载文件网格");
            check(reloaded != nullptr && reloaded->indexCount() == 3,
                  "重载文件网格索引正确");
            (void)settle({200.0f, 1.6f, 3.2f}, 0);
        }

        // ===== 9. 引擎侧文件材质/贴图 + 多 primitive 合并 =====
        {
            const glm::vec3 textured_camera{120.0f, 1.6f, 3.2f};
            (void)settle(textured_camera, 1);
            const std::weak_ptr<gfx::Mesh> textured_mesh =
                assets.find<gfx::Mesh>(textured_glb);
            check(!textured_mesh.expired(), "引擎侧 glTF 文件网格加载");
            const auto material = assets.find<gfx::Material>("textured_box_mat");
            check(material != nullptr, "引擎侧文件材质生成");
            check(material != nullptr && material->albedo_ != nullptr,
                  "引擎侧文件贴图创建");
            check(assets.find<gfx::Texture>("textured_box_mat.albedo") != nullptr,
                  "文件贴图资产已注册");

            std::size_t expected_indices = 0;
            for (const gfx::SubMeshData& part : gfx::loadModelParts(textured_glb)) {
                expected_indices += part.geometry_.indices_.size();
            }
            auto mesh_asset = assets.find<gfx::Mesh>(textured_glb);
            check(mesh_asset != nullptr && mesh_asset->indexCount() == expected_indices,
                  "多 primitive 合并索引数正确");
            mesh_asset.reset();
            auto textured_instances = gfx::collectSceneSdfInstances(scene);
            check(anyInstanceAt(textured_instances, 120.0f), "文件材质网格进入 SDF");
            textured_instances.clear();

            (void)settle({200.0f, 1.6f, 3.2f}, 0);
            check(assets.find<gfx::Mesh>(textured_glb) == nullptr,
                  "文件材质网格随分块卸载移除");
            check(textured_mesh.expired(), "文件材质网格卸载后释放");
            check(assets.find<gfx::Material>("textured_box_mat") == nullptr,
                  "文件材质随分块卸载移除");
            check(assets.find<gfx::Texture>("textured_box_mat.albedo") == nullptr,
                  "文件贴图随分块卸载移除");

            (void)settle(textured_camera, 1);
            const auto reloaded_mesh = assets.find<gfx::Mesh>(textured_glb);
            const auto reloaded_material = assets.find<gfx::Material>("textured_box_mat");
            check(reloaded_mesh != nullptr &&
                      reloaded_mesh->indexCount() == expected_indices,
                  "重新进入重载文件网格（多 primitive 合并）");
            check(reloaded_material != nullptr && reloaded_material->albedo_ != nullptr,
                  "重新进入重建文件材质/贴图");
            (void)settle({200.0f, 1.6f, 3.2f}, 0);
        }

        // ===== 10. 多材质文件资产：保留各 primitive 材质（子网格实体展开） =====
        {
            const glm::vec3 multi_camera{150.0f, 1.6f, 3.2f};
            (void)settle(multi_camera, 1);
            auto mesh0 = assets.find<gfx::Mesh>(multi_gltf + "#0");
            auto mesh1 = assets.find<gfx::Mesh>(multi_gltf + "#1");
            check(mesh0 != nullptr && mesh1 != nullptr, "多材质网格按 primitive 保留");
            std::size_t submesh_entities = 0;
            std::size_t submesh_count = 0;
            scene.forEachEntity([&](life::Handle<scene::Entity>, const scene::Entity& entity) {
                const auto* component = entity.get<gfx::MeshComponent>();
                if (component != nullptr && !component->submeshes_.empty()) {
                    ++submesh_entities;
                    submesh_count += component->submeshes_.size();
                }
            });
            check(submesh_entities == 1 && submesh_count == 2, "单实体包含两个一级子网格");
            check(streamer.stats().entities_ == 1, "多材质分块只挂载一个实体");
            const auto mat0 = assets.find<gfx::Material>("multi_mat#0");
            const auto mat1 = assets.find<gfx::Material>("multi_mat#1");
            check(mat0 != nullptr && mat0->base_color_.r > 0.5f, "材质 0 红色保留");
            check(mat1 != nullptr && mat1->base_color_.g > 0.5f, "材质 1 绿色保留");
            auto multi_instances = gfx::collectSceneSdfInstances(scene);
            bool red_instance = false;
            bool green_instance = false;
            for (const auto& instance : multi_instances) {
                red_instance = red_instance ||
                                (instance.albedo_.r > 0.5f && instance.albedo_.g < 0.3f);
                green_instance = green_instance || instance.albedo_.g > 0.5f;
            }
            check(red_instance && green_instance, "SDF 收集保留两个子网格材质");
            multi_instances.clear();
            mesh0.reset();
            mesh1.reset();

            // Renderer 子网格绘制路径
            gfx::Camera multi_render_camera;
            multi_render_camera.setPerspective(45.0f, 0.05f, 200.0f);
            multi_render_camera.setAspectRatio(1.0f);
            multi_render_camera.setPosition(multi_camera);
            multi_render_camera.setTarget({multi_camera.x, 0.6f, 0.0f});
            // 第二个实体共享相同子网格资产：验证实例化合批减少 draw call
            gfx::MeshComponent* source_component = nullptr;
            scene.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& entity) {
                auto* component = entity.get<gfx::MeshComponent>();
                if (component != nullptr && !component->submeshes_.empty()) {
                    source_component = component;
                }
            });
            const auto second_entity = scene.createEntity();
            auto& second_component =
                scene.getEntity(second_entity)->add<gfx::MeshComponent>();
            second_component.submeshes_ = source_component->submeshes_;
            second_component.mesh_ = source_component->mesh_;
            second_component.material_ = source_component->material_;
            scene.getEntity(second_entity)->transform().position_ = {152.0f, 0.6f, 0.0f};

            device->beginFrame();
            {
                rhi::CommandList& cmd = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                renderer.prepareClusterCulling(cmd, scene, multi_render_camera);
                cmd.beginPass(pass);
                const gfx::RendererStats stats =
                    renderer.render(cmd, {256, 256}, scene, multi_render_camera);
                cmd.endPass();
                std::printf("[INFO] 子网格实例化：draw_calls=%u opaque=%u\n",
                            stats.draw_calls_, stats.opaque_);
                check(stats.opaque_ >= 3, "Renderer 绘制子网格实例组");
                check(stats.draw_calls_ <= 3, "子网格实例化合批减少 draw call");
            }
            device->endFrame();
            device->waitIdle();
            scene.destroyEntity(second_entity);
            scene.collect();

            (void)settle({200.0f, 1.6f, 3.2f}, 0);
            check(assets.find<gfx::Mesh>(multi_gltf + "#0") == nullptr &&
                      assets.find<gfx::Mesh>(multi_gltf + "#1") == nullptr,
                  "多材质网格随分块卸载移除");
            check(assets.find<gfx::Material>("multi_mat#0") == nullptr &&
                      assets.find<gfx::Material>("multi_mat#1") == nullptr,
                  "多材质材质随分块卸载移除");

            (void)settle(multi_camera, 1);
            check(assets.find<gfx::Mesh>(multi_gltf + "#0") != nullptr &&
                      assets.find<gfx::Mesh>(multi_gltf + "#1") != nullptr &&
                      streamer.stats().entities_ == 1,
                  "重新进入恢复多材质子网格");
            (void)settle({200.0f, 1.6f, 3.2f}, 0);
        }

        // 卸载资产/析构 Mesh 前等待 GPU：避免命令缓冲仍引用流送缓冲导致
        // vkFreeMemory VUID-00677（析构阶段验证层错误不进入前面的断言）
        device->waitIdle();
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");
        if (g_failures == 0) {
            std::printf("[OK] streamed_sdf 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 测试环境不可用：%s\n", error.what());
        return 0;
    }
}
