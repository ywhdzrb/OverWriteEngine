// 网格：顶点/索引数据的 GPU 持有者（基于 RHI 缓冲，无图形 API 细节）。
// 职责：把顶点/索引上传为后端无关的 GPU 缓冲；提供绘制所需的缓冲引用。
// 所有权：工厂返回 shared_ptr——可被多个实体（MeshComponent）复用，生命周期共享。
// 依赖：rhi::Device（构造与工厂需要，用于创建缓冲）。
// 线程安全：创建限主线程。

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include <glm/glm.hpp>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class StreamedMeshPool;

// 顶点格式：位置 + 法线 + UV + 顶点色（与 object.vert 的输入布局一致）。
// 顶点色作为材质基色的乘数：内置几何用它区分朝向，导入模型填白色。
// 字段顺序即内存布局，改动必须同步 Renderer 的属性偏移。
struct Vertex {
    glm::vec3 position_{0.0f};
    glm::vec3 normal_{0.0f, 1.0f, 0.0f};
    glm::vec2 uv_{0.0f};
    glm::vec3 color_{1.0f};
};

// 形态键：逐顶点位置/法线增量（glTF morph target 语义，权重可叠加）。
// FBX morpher 的多 keyframe 通道用 channel_ + target_weight_ 表达：同一通道
// 的多个形状按通道权重在 target_weight_ 之间线性插值（setMorphChannelWeights）。
struct MorphTarget {
    std::string name_;
    std::vector<glm::vec3> position_deltas_;
    std::vector<glm::vec3> normal_deltas_;
    // 通道分组：-1 = 独立目标（每个 target 自成一通道）；>=0 表示同通道的
    // 一个关键形状（同一 channel 值按 target_weight_ 插值）
    int channel_ = -1;
    // 通道名（FBX blend channel 原名；多 node 网格合并时按它归组）。
    // 空 = 用 name_ 作为分组键
    std::string channel_name_;
    // 该形状在通道权重轴上的位置（FBX blend keyframe 的 target_weight）
    float target_weight_ = 1.0f;
};

class Mesh {
public:
    // 上传几何数据（后端内部经暂存缓冲拷贝到设备内存）；dynamic = 顶点每帧可变
    Mesh(rhi::Device& device, std::span<const Vertex> vertices,
         std::span<const std::uint32_t> indices, bool dynamic = false);
    // 带形态键：顶点缓冲自动改为动态，setMorphWeights 重算并上传
    Mesh(rhi::Device& device, std::span<const Vertex> vertices,
         std::span<const std::uint32_t> indices,
         std::span<const MorphTarget> morph_targets, bool dynamic = false);
    ~Mesh();
    Mesh(const Mesh&) = delete;
    Mesh& operator=(const Mesh&) = delete;
    Mesh(Mesh&&) = delete;
    Mesh& operator=(Mesh&&) = delete;

    // 内置几何：等边三角形（红绿蓝三顶点）；返回共享指针，可被多实体复用
    [[nodiscard]] static std::shared_ptr<Mesh> createTriangle(rhi::Device& device);
    // 内置几何：单位立方体（六面各一色，法线与 UV 齐备）
    [[nodiscard]] static std::shared_ptr<Mesh> createCube(rhi::Device& device);
    // 内置几何：棋盘格地面（y=0 平面，蓝灰双色交替；size 为边长，cells 为每边格数）
    [[nodiscard]] static std::shared_ptr<Mesh> createCheckerboard(rhi::Device& device,
                                                                  float size = 20.0f,
                                                                  int cells = 20);
    // 内置几何：单色平面（y=0，白色顶点，UV 0..1；配合材质纹理与 uv_scale 使用）
    [[nodiscard]] static std::shared_ptr<Mesh> createPlane(rhi::Device& device,
                                                           float size = 20.0f);
    // 内置几何：UV 球（经纬细分；radius 为半径）
    [[nodiscard]] static std::shared_ptr<Mesh> createSphere(rhi::Device& device,
                                                            float radius = 0.5f,
                                                            std::uint32_t segments = 32,
                                                            std::uint32_t rings = 16);

    // OBJ 模型加载（tinyobjloader）：位置/法线/UV；缺失的属性用默认值补齐。
    // 顶点色统一白色（由材质与光照着色）。失败抛 std::runtime_error。
    [[nodiscard]] static std::shared_ptr<Mesh> loadObj(rhi::Device& device,
                                                       std::string_view path);

    // 模型加载：按扩展名分发 .obj / .gltf / .glb / .fbx（其余格式抛异常）
    [[nodiscard]] static std::shared_ptr<Mesh> load(rhi::Device& device,
                                                    std::string_view path);

    // 动态网格（顶点每帧可变）：水体/粒子等使用；顶点数创建后不可变
    [[nodiscard]] static std::shared_ptr<Mesh> createDynamic(rhi::Device& device,
                                                             std::span<const Vertex> vertices,
                                                             std::span<const std::uint32_t> indices);
    // 更新顶点（仅动态网格；顶点数须与创建时一致）
    void updateVertices(std::span<const Vertex> vertices);
    // 形态键权重：size 不超过目标数，缺省视为 0；按 base + Σ w*delta 重算并上传。
    // 无形态键时抛异常。权重可为任意有限值（glTF 允许 >1）。
    void setMorphWeights(std::span<const float> weights);
    // 通道权重：按通道内插值（FBX morpher 语义），size 不超过 morphChannelCount()。
    // 单目标通道按 w / target_weight 应用；多目标通道在相邻 keyframe 之间线性
    // 混合，超出权重轴两端时夹到端点形状（与 setMorphWeights 的直接叠加不同）。
    void setMorphChannelWeights(std::span<const float> weights);
    [[nodiscard]] std::size_t morphTargetCount() const noexcept {
        return morph_targets_.size();
    }
    [[nodiscard]] std::size_t morphChannelCount() const noexcept {
        return morph_channels_.size();
    }
    [[nodiscard]] std::span<const float> morphWeights() const noexcept {
        return morph_weights_;
    }

    // 动态几何（容量固定、顶点/索引数每帧可变）：等值面提取等场景使用。
    // updateGeometry 刷新的数量即绘制数量（Renderer 读取 indexCount）。
    [[nodiscard]] static std::shared_ptr<Mesh> createDynamicGeometry(
        rhi::Device& device, std::uint32_t max_vertex_count, std::uint32_t max_index_count);
    // 流式网格：预分配容量（主机可见动态缓冲），分帧上传；finalize 前不参与绘制/SDF。
    [[nodiscard]] static std::shared_ptr<Mesh> createStreamed(rhi::Device& device,
                                                              std::uint32_t max_vertex_count,
                                                              std::uint32_t max_index_count);
    // 池化 device-local 流式网格：容量取自缓冲池类，反复加载不重新分配
    [[nodiscard]] static std::shared_ptr<Mesh> createStreamed(rhi::Device& device,
                                                              StreamedMeshPool& pool,
                                                              std::uint32_t max_vertex_count,
                                                              std::uint32_t max_index_count);
    // 返回 false 表示无空闲暂存槽位（调用方下一帧重试）
    bool uploadVertexRange(std::uint32_t offset, std::span<const Vertex> vertices);
    bool uploadIndexRange(std::uint32_t offset, std::span<const std::uint32_t> indices);
    void finalizeStreamed(std::uint32_t vertex_count, std::uint32_t index_count);
    // 更新动态几何内容（数量不超过创建容量）
    void updateGeometry(std::span<const Vertex> vertices, std::span<const std::uint32_t> indices);

    [[nodiscard]] rhi::Buffer& vertexBuffer() noexcept;
    [[nodiscard]] rhi::Buffer& indexBuffer() noexcept;
    [[nodiscard]] std::uint32_t indexCount() const noexcept;
    // 网格内容修订号：任何顶点/索引更新（含流式分块上传）都会递增。
    // 供 SDF clipmap 等缓存判断"同一指针下内容是否变化"。
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }

    // 包围球（模型空间）：视锥剔除用；动态几何在 update 后自动重算
    [[nodiscard]] const glm::vec3& boundsCenter() const noexcept;
    [[nodiscard]] float boundsRadius() const noexcept;

    // CPU 侧几何副本（构建 SDF/导航等 CPU 处理用；返回当前有效数量）。
    // 生命周期与 Mesh 相同；异步 SDF 构建需持有 Mesh 的共享指针。
    [[nodiscard]] std::span<const Vertex> cpuVertices() const noexcept {
        return {cpu_vertices_.data(), vertex_count_};
    }
    [[nodiscard]] std::span<const std::uint32_t> cpuIndices() const noexcept {
        return {cpu_indices_.data(), index_count_};
    }

private:
    struct StreamedTag {};
    struct PooledTag {};
    Mesh(rhi::Device& device, std::uint32_t max_vertex_count, std::uint32_t max_index_count,
         StreamedTag);
    Mesh(rhi::Device& device, std::shared_ptr<rhi::Buffer> vertex_buffer,
         std::shared_ptr<rhi::Buffer> index_buffer, PooledTag);
    std::unique_ptr<rhi::Buffer> vertex_buffer_;
    std::unique_ptr<rhi::Buffer> index_buffer_;
    std::shared_ptr<rhi::Buffer> pooled_vertex_buffer_;
    std::shared_ptr<rhi::Buffer> pooled_index_buffer_;
    rhi::Device* stream_device_ = nullptr;
    std::uint32_t index_count_ = 0;
    std::uint32_t vertex_count_ = 0;
    std::uint32_t vertex_capacity_ = 0;
    std::uint32_t index_capacity_ = 0;
    bool dynamic_ = false;
    glm::vec3 bounds_center_{0.0f};
    float bounds_radius_ = 0.0f;
    std::vector<Vertex> cpu_vertices_;
    std::vector<std::uint32_t> cpu_indices_;
    std::vector<Vertex> base_vertices_;       // 形态键基准
    std::vector<MorphTarget> morph_targets_;
    std::vector<std::vector<std::uint32_t>> morph_channels_;
    std::vector<float> morph_weights_;
    std::uint64_t revision_ = 0;

    void recomputeBounds(std::span<const Vertex> vertices) noexcept;
    void applyMorphWeights();
};

} // namespace ow::gfx
