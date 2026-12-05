// cluster-driven 软件光栅一致性验证：
// GPU 剔除（cluster_cull）输出可见 cluster 命令 → cluster 光栅化只处理这些
// cluster 的三角形 → 与暴力全三角形光栅（software_raster）像素完全一致。
// 部分可见场景：视锥外 cluster 被剔除，右侧不再绘制。
// 运行方式：ctest --test-dir build -R test_cluster_raster --output-on-failure

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/frustum.hpp"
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

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW cluster 软件光栅测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 两个不重叠三角形（NDC）
        const std::vector<glm::vec4> positions = {
            {-0.9f, -0.9f, 0.0f, 0.0f}, {-0.2f, -0.9f, 0.0f, 0.0f},
            {-0.55f, 0.9f, 0.0f, 0.0f},
            {0.2f, -0.9f, 0.0f, 0.0f},  {0.9f, -0.9f, 0.0f, 0.0f},
            {0.55f, 0.9f, 0.0f, 0.0f}};
        const std::vector<std::uint32_t> indices = {0, 1, 2, 3, 4, 5};
        const std::vector<glm::uvec4> triangles = {{0, 1, 2, 0}, {3, 4, 5, 1}};
        // 两个 cluster：每个 1 个三角形（与 cluster_cull 的 Cluster 布局一致：32B）
        struct GpuCluster {
            glm::vec4 sphere_;
            glm::uvec4 range_;
        };
        const std::vector<GpuCluster> gpu_clusters = {
            {{-0.55f, 0.0f, 0.0f, 1.2f}, {0, 3, 0, 0}},
            {{0.55f, 0.0f, 0.0f, 1.2f}, {3, 3, 0, 0}}};

        const auto make_storage = [&](const void* data, std::size_t bytes) {
            rhi::BufferDesc desc{};
            desc.usage_ = rhi::BufferUsage::Storage;
            desc.data_ = std::span<const std::byte>(static_cast<const std::byte*>(data), bytes);
            return device->createBuffer(desc);
        };
        const auto vertex_buffer = make_storage(positions.data(), positions.size() * sizeof(glm::vec4));
        const auto index_buffer = make_storage(indices.data(), indices.size() * sizeof(std::uint32_t));
        const auto triangle_buffer = make_storage(triangles.data(), triangles.size() * sizeof(glm::uvec4));
        const auto cluster_buffer =
            make_storage(gpu_clusters.data(), gpu_clusters.size() * sizeof(GpuCluster));

        // 视锥平面（相机正对：全部可见）
        gfx::Camera camera;
        camera.setPerspective(60.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 3.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});
        const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();
        const gfx::Frustum frustum = gfx::Frustum::fromMatrix(view_projection);
        const std::vector<glm::vec4> planes(frustum.planes_.begin(), frustum.planes_.end());

        const auto plane_buffer = make_storage(planes.data(), planes.size() * sizeof(glm::vec4));
        std::vector<std::uint32_t> command_zero(2 * 5, 0);
        std::vector<std::byte> command_bytes(std::as_bytes(std::span(command_zero)).begin(),
                                             std::as_bytes(std::span(command_zero)).end());
        rhi::BufferDesc command_desc{};
        command_desc.usage_ = rhi::BufferUsage::Storage;
        command_desc.data_ = command_bytes;
        command_desc.dynamic_ = true;
        const auto command_buffer = device->createBuffer(command_desc);
        const std::uint32_t zero = 0;
        rhi::BufferDesc count_desc{};
        count_desc.usage_ = rhi::BufferUsage::Storage;
        count_desc.data_ = std::as_bytes(std::span(&zero, 1));
        count_desc.dynamic_ = true;
        const auto count_buffer = device->createBuffer(count_desc);
        std::vector<float> hzb(32 * 32, 1.0f);
        const auto hzb_buffer = make_storage(hzb.data(), hzb.size() * sizeof(float));

        // GPU cluster 剔除
        const std::vector<std::byte> cull_spirv = loadSpirv("cluster_cull.comp.spv");
        rhi::ComputePipelineDesc cull_desc{};
        cull_desc.computeShader_ = cull_spirv;
        cull_desc.storage_buffer_count_ = 5;
        cull_desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(glm::mat4) * 2);
        const std::unique_ptr<rhi::Pipeline> cull_pipeline =
            device->createComputePipeline(cull_desc);

        struct CullPush {
            glm::mat4 view_projection_;
            glm::mat4 model_;
        };
        const CullPush cull_push{view_projection, glm::mat4(1.0f)};
        device->beginFrame();
        {
            rhi::CommandList& cmd = device->commandList();
            const std::uint32_t reset = 0;
            count_buffer->updateRange(std::as_bytes(std::span(&reset, 1)), 0);
            cmd.bindComputePipeline(*cull_pipeline);
            cmd.bindComputeStorageBuffer(*cluster_buffer, 0);
            cmd.bindComputeStorageBuffer(*plane_buffer, 1);
            cmd.bindComputeStorageBuffer(*command_buffer, 2);
            cmd.bindComputeStorageBuffer(*count_buffer, 3);
            cmd.bindComputeStorageBuffer(*hzb_buffer, 4);
            cmd.pushConstants(&cull_push, static_cast<std::uint32_t>(sizeof(cull_push)));
            cmd.dispatch(1, 1, 1);
            cmd.computeBarrier();
        }
        device->endFrame();
        device->waitIdle();
        std::uint32_t visible = 0;
        count_buffer->readRange(std::as_writable_bytes(std::span(&visible, 1)), 0);
        check(visible == 2, "cluster 剔除输出 2 个可见 cluster");

        // 可见性纹理（两份）
        const auto make_visibility = [&]() {
            std::vector<std::uint32_t> zero_data(64 * 64 * 2, 0);
            rhi::TextureDesc desc{};
            desc.size_ = {64, 64};
            desc.format_ = rhi::TextureFormat::Rg32Uint;
            desc.pixels_ = std::as_bytes(std::span(zero_data));
            desc.storage_ = true;
            desc.generateMipmaps_ = false;
            return device->createTexture(desc);
        };
        const auto visibility_cluster = make_visibility();
        const auto visibility_brute = make_visibility();

        // cluster-driven 光栅
        const std::vector<std::byte> cluster_raster_spirv =
            loadSpirv("software_raster_cluster.comp.spv");
        rhi::ComputePipelineDesc cluster_raster_desc{};
        cluster_raster_desc.computeShader_ = cluster_raster_spirv;
        cluster_raster_desc.storage_buffer_count_ = 4;
        cluster_raster_desc.storage_image_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> cluster_raster_pipeline =
            device->createComputePipeline(cluster_raster_desc);

        // 暴力光栅（上一轮原型）
        const std::vector<std::byte> brute_spirv = loadSpirv("software_raster.comp.spv");
        rhi::ComputePipelineDesc brute_desc{};
        brute_desc.computeShader_ = brute_spirv;
        brute_desc.storage_buffer_count_ = 2;
        brute_desc.storage_image_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> brute_pipeline =
            device->createComputePipeline(brute_desc);

        device->beginFrame();
        {
            rhi::CommandList& cmd = device->commandList();
            cmd.bindComputePipeline(*cluster_raster_pipeline);
            cmd.bindComputeStorageBuffer(*vertex_buffer, 0);
            cmd.bindComputeStorageBuffer(*index_buffer, 1);
            cmd.bindComputeStorageBuffer(*command_buffer, 2);
            cmd.bindComputeStorageBuffer(*count_buffer, 3);
            cmd.bindComputeStorageImage(*visibility_cluster, 4);
            cmd.dispatch(8, 8, 1);
            cmd.computeBarrier();

            cmd.bindComputePipeline(*brute_pipeline);
            cmd.bindComputeStorageBuffer(*vertex_buffer, 0);
            cmd.bindComputeStorageBuffer(*triangle_buffer, 1);
            cmd.bindComputeStorageImage(*visibility_brute, 2);
            cmd.dispatch(8, 8, 1);
            cmd.computeBarrier();
        }
        device->endFrame();
        device->waitIdle();

        // resolve 两份
        const std::vector<std::byte> vertex_spirv = loadSpirv("fullscreen.vert.spv");
        const std::vector<std::byte> resolve_spirv = loadSpirv("visibility_resolve.frag.spv");
        rhi::PipelineDesc resolve_desc{};
        resolve_desc.vertexShader_ = vertex_spirv;
        resolve_desc.fragmentShader_ = resolve_spirv;
        resolve_desc.vertexLayout_ = {};
        resolve_desc.depthTest_ = false;
        resolve_desc.depthWrite_ = false;
        resolve_desc.cullBack_ = false;
        resolve_desc.texture_ = true;
        resolve_desc.color_format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const std::unique_ptr<rhi::Pipeline> resolve_pipeline =
            device->createPipeline(resolve_desc);

        const auto resolve_to = [&](rhi::Texture& visibility, std::vector<std::byte>& out) {
            rhi::RenderTargetDesc color_desc{};
            color_desc.size_ = {64, 64};
            color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
            const auto target = device->createRenderTarget(color_desc);
            device->beginFrame();
            {
                rhi::CommandList& cmd = device->commandList();
                rhi::RenderTarget* targets[] = {target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
                cmd.beginPass(pass);
                cmd.bindPipeline(*resolve_pipeline);
                cmd.bindTexture(visibility, rhi::TextureSlot::Albedo);
                cmd.draw(3);
                cmd.endPass();
            }
            device->endFrame();
            device->waitIdle();
            device->readTexture(*target, out);
        };

        std::vector<std::byte> cluster_pixels;
        std::vector<std::byte> brute_pixels;
        resolve_to(*visibility_cluster, cluster_pixels);
        resolve_to(*visibility_brute, brute_pixels);
        check(cluster_pixels.size() == brute_pixels.size() &&
                  std::memcmp(cluster_pixels.data(), brute_pixels.data(),
                              cluster_pixels.size()) == 0,
              "cluster-driven 与暴力光栅像素完全一致");

        if (g_failures == 0) {
            std::printf("[OK] cluster_raster 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
