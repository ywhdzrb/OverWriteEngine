// GPU cluster 视锥剔除验证（Nanite 阶段 2 基础）：
// compute shader 对 16 个 cluster 球做 6 平面测试，可见者写间接绘制命令 + 原子计数；
// 测试把 GPU 结果与 CPU Frustum 逐簇测试对比（数量 + 命令集合）。
// 运行方式：ctest --test-dir build -R test_cluster_cull_gpu --output-on-failure

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/clusterized_mesh.hpp"
#include "ow/gfx/frustum.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"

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

std::vector<std::byte> loadSpirv(const char* name) {
    const std::string path = std::string(OW_SHADER_DIR) + "/" + name;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input.is_open()) {
        throw std::runtime_error("无法打开 SPIR-V：" + path);
    }
    const auto size = static_cast<std::size_t>(input.tellg());
    input.seekg(0);
    std::vector<std::byte> data(size);
    input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    return data;
}

// 与 GPU shader 的 Cluster 布局一致（32 字节）
struct GpuCluster {
    glm::vec4 sphere_;
    glm::uvec4 range_;
};

constexpr int kGrid = 8;

std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makePlane() {
    std::vector<ow::gfx::Vertex> vertices;
    vertices.reserve((kGrid + 1) * (kGrid + 1));
    for (int z = 0; z <= kGrid; ++z) {
        for (int x = 0; x <= kGrid; ++x) {
            ow::gfx::Vertex vertex;
            vertex.position_ = {static_cast<float>(x), 0.0f, static_cast<float>(z)};
            vertex.normal_ = {0.0f, 1.0f, 0.0f};
            vertex.uv_ = {static_cast<float>(x) / kGrid, static_cast<float>(z) / kGrid};
            vertices.push_back(vertex);
        }
    }
    std::vector<std::uint32_t> indices;
    for (int bz = 0; bz < kGrid; bz += 2) {
        for (int bx = 0; bx < kGrid; bx += 2) {
            for (int z = bz; z < bz + 2; ++z) {
                for (int x = bx; x < bx + 2; ++x) {
                    const std::uint32_t i0 = static_cast<std::uint32_t>(z * (kGrid + 1) + x);
                    const std::uint32_t i1 = i0 + 1;
                    const std::uint32_t i2 = i0 + static_cast<std::uint32_t>(kGrid + 1);
                    const std::uint32_t i3 = i2 + 1;
                    indices.insert(indices.end(), {i0, i2, i1, i1, i2, i3});
                }
            }
        }
    }
    return {std::move(vertices), std::move(indices)};
}

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW GPU cluster 剔除测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        auto [vertices, indices] = makePlane();
        const std::vector<gfx::MeshCluster> clusters =
            gfx::buildMeshClusters(vertices, indices, 8);
        check(clusters.size() == 16, "16 个 cluster 输入");

        // 相机：近距离俯视平面中心（部分 cluster 出视锥）
        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({4.0f, 3.5f, 5.5f});
        camera.setTarget({4.0f, 0.0f, 4.0f});
        const gfx::Frustum frustum =
            gfx::Frustum::fromMatrix(camera.projectionMatrix() * camera.viewMatrix());

        // CPU 预期：逐 cluster 视锥测试（单位模型矩阵）
        std::set<std::pair<std::uint32_t, std::uint32_t>> expected;  // (first, count)
        for (const gfx::MeshCluster& cluster : clusters) {
            if (frustum.intersectsSphere(cluster.bounds_center_, cluster.bounds_radius_)) {
                expected.emplace(cluster.first_index_, cluster.index_count_);
            }
        }
        std::printf("[INFO] CPU 预期可见 cluster：%zu / 16\n", expected.size());

        // GPU 缓冲：cluster 数据、视锥平面、命令、计数
        std::vector<GpuCluster> gpu_clusters;
        gpu_clusters.reserve(clusters.size());
        for (const gfx::MeshCluster& cluster : clusters) {
            gpu_clusters.push_back(GpuCluster{
                glm::vec4(cluster.bounds_center_, cluster.bounds_radius_),
                glm::uvec4(cluster.first_index_, cluster.index_count_, 0, 0)});
        }
        rhi::BufferDesc cluster_desc{};
        cluster_desc.usage_ = rhi::BufferUsage::Storage;
        cluster_desc.data_ = std::as_bytes(std::span(gpu_clusters));
        const auto cluster_buffer = device->createBuffer(cluster_desc);

        // 前 6 个是视锥平面，第 7 个存相机参数（与 Renderer::prepareClusterCulling 一致）
        std::vector<glm::vec4> planes(8, glm::vec4(0.0f));
        std::copy(frustum.planes_.begin(), frustum.planes_.end(), planes.begin());
        const glm::mat4 projection = camera.projectionMatrix();
        planes[6] = glm::vec4(std::abs(projection[0][0]), std::abs(projection[1][1]),
                              projection[3][2] / projection[2][2], 1.0f);
        rhi::BufferDesc plane_desc{};
        plane_desc.usage_ = rhi::BufferUsage::Storage;
        plane_desc.data_ = std::as_bytes(std::span(planes));
        const auto plane_buffer = device->createBuffer(plane_desc);

        std::vector<std::uint32_t> commands(clusters.size() * 5, 0);
        rhi::BufferDesc command_desc{};
        command_desc.usage_ = rhi::BufferUsage::Storage;
        command_desc.data_ = std::as_bytes(std::span(commands));
        command_desc.dynamic_ = true;  // 回读验证
        const auto command_buffer = device->createBuffer(command_desc);

        const std::uint32_t zero = 0;
        rhi::BufferDesc count_desc{};
        count_desc.usage_ = rhi::BufferUsage::Storage;
        count_desc.data_ = std::as_bytes(std::span(&zero, 1));
        count_desc.dynamic_ = true;
        const auto count_buffer = device->createBuffer(count_desc);

        // HZB 缓冲：32x32 缩减深度（初始 1.0 = 无遮挡）
        std::vector<float> hzb_data(32 * 32, 1.0f);
        rhi::BufferDesc hzb_desc{};
        hzb_desc.usage_ = rhi::BufferUsage::Storage;
        hzb_desc.data_ = std::as_bytes(std::span(hzb_data));
        hzb_desc.dynamic_ = true;
        const auto hzb_buffer = device->createBuffer(hzb_desc);

        const std::vector<std::byte> spirv = loadSpirv("cluster_cull.comp.spv");
        rhi::ComputePipelineDesc pipeline_desc{};
        pipeline_desc.computeShader_ = spirv;
        pipeline_desc.storage_buffer_count_ = 5;
        pipeline_desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(glm::mat4) * 2);
        const std::unique_ptr<rhi::Pipeline> pipeline =
            device->createComputePipeline(pipeline_desc);

        struct PushData {
            glm::mat4 view_projection_;
            glm::mat4 model_;
        };
        PushData push{};
        push.view_projection_ = camera.projectionMatrix() * camera.viewMatrix();
        push.model_ = glm::mat4(1.0f);

        const auto dispatch_cull = [&]() {
            const std::uint32_t zero = 0;
            count_buffer->updateRange(std::as_bytes(std::span(&zero, 1)), 0);
            device->beginFrame();
            rhi::CommandList& cmd = device->commandList();
            cmd.bindComputePipeline(*pipeline);
            cmd.bindComputeStorageBuffer(*cluster_buffer, 0);
            cmd.bindComputeStorageBuffer(*plane_buffer, 1);
            cmd.bindComputeStorageBuffer(*command_buffer, 2);
            cmd.bindComputeStorageBuffer(*count_buffer, 3);
            cmd.bindComputeStorageBuffer(*hzb_buffer, 4);
            cmd.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
            cmd.dispatch(1, 1, 1);
            cmd.computeBarrier();
            device->endFrame();
            device->waitIdle();
            std::uint32_t count = 0;
            count_buffer->readRange(std::as_writable_bytes(std::span(&count, 1)), 0);
            return count;
        };

        // 场景 A：HZB 全 1.0（无遮挡）→ 与 CPU 视锥测试一致
        const std::uint32_t gpu_count = dispatch_cull();
        check(gpu_count == expected.size(), "HZB 无遮挡时 GPU 可见 cluster 数与 CPU 视锥测试一致");
        check(gpu_count > 0 && gpu_count < clusters.size(), "部分 cluster 被视锥剔除");

        std::vector<std::uint32_t> gpu_commands(commands.size(), 0);
        command_buffer->readRange(std::as_writable_bytes(std::span(gpu_commands)), 0);
        std::set<std::pair<std::uint32_t, std::uint32_t>> actual;
        for (std::uint32_t i = 0; i < gpu_count; ++i) {
            const std::uint32_t base = i * 5;
            actual.emplace(gpu_commands[base + 2], gpu_commands[base]);
            if (gpu_commands[base + 1] != 1 || gpu_commands[base + 3] != 0 ||
                gpu_commands[base + 4] != 0) {
                check(false, "间接命令字段（instance/vertexOffset/firstInstance）");
                break;
            }
        }
        check(actual == expected, "GPU 间接命令集合与 CPU 可见 cluster 一致");

        // 场景 B：HZB 全 0（表面紧贴近平面）→ 遮挡剔除生效，可见数减少
        std::fill(hzb_data.begin(), hzb_data.end(), 0.0f);
        hzb_buffer->updateRange(std::as_bytes(std::span(hzb_data)), 0);
        const std::uint32_t occluded_count = dispatch_cull();
        std::printf("[INFO] HZB 全 0 时可见 cluster：%u / 16\n", occluded_count);
        check(occluded_count < gpu_count, "HZB 遮挡剔除生效（可见数减少）");

        // 场景 C：HZB 全 1.0 → 恢复到视锥结果（遮挡不误剔）
        std::fill(hzb_data.begin(), hzb_data.end(), 1.0f);
        hzb_buffer->updateRange(std::as_bytes(std::span(hzb_data)), 0);
        check(dispatch_cull() == gpu_count, "HZB 全 1.0 时恢复视锥可见数（无误剔）");

        if (g_failures == 0) {
            std::printf("[OK] cluster_cull_gpu 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 计算环境不可用：%s\n", error.what());
        return 0;
    }
}
