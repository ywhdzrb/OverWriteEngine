// 硬件光追 RHI 测试：BLAS/TLAS 构建 + compute shader ray query。
// 覆盖：无索引/带索引几何、实例变换与 custom index、TLAS 重建、
// 命中/未命中、距离与图元索引回读、验证层零错误。
// 运行方式：ctest --test-dir build -R test_ray_tracing --output-on-failure

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "ow/gfx/platform.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;
constexpr std::size_t kRayCount = 5;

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

std::array<float, 12> translation(float x, float y, float z) {
    return {1.0f, 0.0f, 0.0f, x,
            0.0f, 1.0f, 0.0f, y,
            0.0f, 0.0f, 1.0f, z};
}

void expectHit(const std::vector<float>& result, std::size_t ray, float distance,
               std::uint32_t custom_index) {
    const float hit = result[ray * 4 + 0];
    const float t = result[ray * 4 + 1];
    const float custom = result[ray * 4 + 2];
    char name[160];
    std::snprintf(name, sizeof(name), "射线 %zu 命中 t=%.2f custom=%u", ray, distance,
                  custom_index);
    check(hit > 0.5f && std::abs(t - distance) < 0.01f &&
              static_cast<std::uint32_t>(std::lround(custom)) == custom_index,
          name);
}

void expectMiss(const std::vector<float>& result, std::size_t ray) {
    char name[96];
    std::snprintf(name, sizeof(name), "射线 %zu 未命中", ray);
    check(result[ray * 4 + 0] < 0.5f, name);
}

void readback(const std::unique_ptr<ow::rhi::Buffer>& buffer, std::vector<float>& result) {
    result.assign(kRayCount * 4, -1.0f);
    buffer->readRange(std::as_writable_bytes(std::span(result)), 0);
}

} // namespace

int main() {
    using namespace ow;
    bool rt_capable = false;

    try {
        gfx::Platform platform;
        gfx::Window window("OW 硬件光追测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }
        if (!device->rayTracingSupported()) {
            std::printf("[SKIP] 设备不支持 VK_KHR_acceleration_structure + ray_query\n");
            return 0;
        }
        rt_capable = true;
        check(true, "硬件光追扩展与特性可用");

        const std::vector<std::byte> spirv = loadSpirv("ray_query_test.comp.spv");
        check(!spirv.empty(), "ray_query_test.comp.spv 加载");

        // 无索引三角形：覆盖 (-1,-1)..(1,1)，位于 z=0
        const std::vector<float> triangle_vertices = {
            -1.0f, -1.0f, 0.0f,
             1.0f, -1.0f, 0.0f,
             0.0f,  1.0f, 0.0f,
        };
        rhi::RayTracingGeometryDesc triangle_desc{};
        triangle_desc.vertices_ = triangle_vertices;
        const std::unique_ptr<rhi::RayTracingGeometry> triangle =
            device->createRayTracingGeometry(triangle_desc);
        check(triangle != nullptr, "BLAS 创建（无索引三角形）");

        // 带索引四边形：4 顶点 2 三角形
        const std::vector<float> quad_vertices = {
            -1.0f, -1.0f, 0.0f,
             1.0f, -1.0f, 0.0f,
             1.0f,  1.0f, 0.0f,
            -1.0f,  1.0f, 0.0f,
        };
        const std::vector<std::uint32_t> quad_indices = {0, 1, 2, 0, 2, 3};
        rhi::RayTracingGeometryDesc quad_desc{};
        quad_desc.vertices_ = quad_vertices;
        quad_desc.indices_ = quad_indices;
        const std::unique_ptr<rhi::RayTracingGeometry> quad =
            device->createRayTracingGeometry(quad_desc);
        check(quad != nullptr, "BLAS 创建（带索引四边形）");

        const std::unique_ptr<rhi::RayTracingScene> scene = device->createRayTracingScene();
        check(scene != nullptr, "TLAS 创建");

        rhi::ComputePipelineDesc pipeline_desc{};
        pipeline_desc.computeShader_ = spirv;
        pipeline_desc.storage_buffer_count_ = 1;
        pipeline_desc.ray_tracing_scene_ = true;
        const std::unique_ptr<rhi::Pipeline> pipeline =
            device->createComputePipeline(pipeline_desc);
        check(pipeline != nullptr, "光追计算管线创建");

        std::vector<float> initial(kRayCount * 4, -1.0f);
        rhi::BufferDesc buffer_desc{};
        buffer_desc.usage_ = rhi::BufferUsage::Storage;
        buffer_desc.data_ = std::as_bytes(std::span(initial));
        buffer_desc.dynamic_ = true;
        const std::unique_ptr<rhi::Buffer> output = device->createBuffer(buffer_desc);

        // 第一阶段：两个无索引三角形实例，分别在 x=0 与 x=5
        {
            std::vector<rhi::RayTracingInstanceDesc> instances(2);
            instances[0].geometry_ = triangle.get();
            instances[0].transform_ = translation(0.0f, 0.0f, 0.0f);
            instances[0].instance_custom_index_ = 7;
            instances[1].geometry_ = triangle.get();
            instances[1].transform_ = translation(5.0f, 0.0f, 0.0f);
            instances[1].instance_custom_index_ = 9;
            scene->update(instances);

            device->beginFrame();
            rhi::CommandList& commands = device->commandList();
            commands.bindComputePipeline(*pipeline);
            commands.bindComputeStorageBuffer(*output, 0);
            commands.bindComputeRayTracingScene(*scene, 1);
            commands.dispatch(1, 1, 1);
            commands.computeBarrier();
            device->endFrame();
            device->waitIdle();

            std::vector<float> result;
            readback(output, result);
            expectHit(result, 0, 2.0f, 7);
            expectHit(result, 1, 2.0f, 9);
            expectMiss(result, 2);  // 反方向
            expectMiss(result, 3);  // 两个实例之间的空隙
            expectMiss(result, 4);  // 第二阶段才放几何的位置
            check(static_cast<std::uint32_t>(std::lround(result[0 * 4 + 3])) == 0,
                  "三角形图元索引为 0");
        }

        // 第二阶段：TLAS 重建，三角形移到 x=10，x=5 换成带索引四边形
        {
            std::vector<rhi::RayTracingInstanceDesc> instances(3);
            instances[0].geometry_ = triangle.get();
            instances[0].transform_ = translation(0.0f, 0.0f, 0.0f);
            instances[0].instance_custom_index_ = 7;
            instances[1].geometry_ = quad.get();
            instances[1].transform_ = translation(5.0f, 0.0f, 0.0f);
            instances[1].instance_custom_index_ = 11;
            instances[2].geometry_ = triangle.get();
            instances[2].transform_ = translation(10.0f, 0.0f, 0.0f);
            instances[2].instance_custom_index_ = 9;
            scene->update(instances);

            device->beginFrame();
            rhi::CommandList& commands = device->commandList();
            commands.bindComputePipeline(*pipeline);
            commands.bindComputeStorageBuffer(*output, 0);
            commands.bindComputeRayTracingScene(*scene, 1);
            commands.dispatch(1, 1, 1);
            commands.computeBarrier();
            device->endFrame();
            device->waitIdle();

            std::vector<float> result;
            readback(output, result);
            expectHit(result, 0, 2.0f, 7);
            expectHit(result, 1, 2.0f, 11);
            expectMiss(result, 2);
            expectMiss(result, 3);
            expectHit(result, 4, 2.0f, 9);
            const int quad_primitive =
                static_cast<int>(std::lround(result[1 * 4 + 3]));
            check(quad_primitive == 1,
                  "四边形上半三角形图元索引为 1（索引缓冲生效）");
        }

        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] 硬件光追全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        // 设备已确认支持光追后，任何异常都是真实失败而不是环境跳过
        if (rt_capable) {
            std::printf("[FAIL] 光追执行异常：%s\n", error.what());
            return 1;
        }
        std::printf("[SKIP] 光追环境不可用：%s\n", error.what());
        return 0;
    }
}
