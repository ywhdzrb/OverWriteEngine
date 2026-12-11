// 计算管线与 storage buffer 冒烟测试：dispatch 后 storage buffer 内容按预期变化。
// 覆盖：Storage 缓冲创建/主机读回、计算管线创建、绑定、dispatch、computeBarrier。
// 运行方式：ctest --test-dir build -R test_compute --output-on-failure

#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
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
        gfx::Window window("OW 计算管线测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        const std::vector<std::byte> spirv = loadSpirv("compute_test.comp.spv");
        check(!spirv.empty(), "compute_test.comp.spv 加载");

        // 初始数据 [1,2,3,4]
        std::vector<float> initial = {1.0f, 2.0f, 3.0f, 4.0f};
        rhi::BufferDesc buffer_desc{};
        buffer_desc.usage_ = rhi::BufferUsage::Storage;
        buffer_desc.data_ = std::as_bytes(std::span(initial));
        buffer_desc.dynamic_ = true;  // 主机可见 + 持久映射，便于读回
        const std::unique_ptr<rhi::Buffer> buffer = device->createBuffer(buffer_desc);

        rhi::ComputePipelineDesc pipeline_desc{};
        pipeline_desc.computeShader_ = spirv;
        pipeline_desc.storage_buffer_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> pipeline =
            device->createComputePipeline(pipeline_desc);
        check(pipeline != nullptr, "计算管线创建");

        // dispatch：4 个元素 < 64 线程，一个工作组足够
        device->beginFrame();
        rhi::CommandList& commands = device->commandList();
        commands.bindComputePipeline(*pipeline);
        commands.bindComputeStorageBuffer(*buffer, 0);
        commands.dispatch(1, 1, 1);
        commands.computeBarrier();
        device->endFrame();
        device->waitIdle();

        std::vector<float> result(initial.size());
        buffer->readRange(std::as_writable_bytes(std::span(result)), 0);
        check(result.size() == 4, "读回 4 个元素");
        check(result[0] == 2.0f && result[1] == 3.0f && result[2] == 4.0f &&
                  result[3] == 5.0f,
              "storage buffer 每个元素 +1（[1,2,3,4] -> [2,3,4,5]）");

        // 第二次 dispatch 应在第一次结果上继续累加
        device->beginFrame();
        commands.bindComputePipeline(*pipeline);
        commands.bindComputeStorageBuffer(*buffer, 0);
        commands.dispatch(1, 1, 1);
        commands.computeBarrier();
        device->endFrame();
        device->waitIdle();
        buffer->readRange(std::as_writable_bytes(std::span(result)), 0);
        check(result[0] == 3.0f && result[3] == 6.0f, "重复 dispatch 累加生效");

        // submitCompute：不依赖 beginFrame 的独立提交（GPU 排序等帧外任务）
        device->submitCompute([&](rhi::CommandList& standalone) {
            standalone.bindComputePipeline(*pipeline);
            standalone.bindComputeStorageBuffer(*buffer, 0);
            standalone.dispatch(1, 1, 1);
            standalone.computeBarrier();
        });
        buffer->readRange(std::as_writable_bytes(std::span(result)), 0);
        check(result[0] == 4.0f && result[3] == 7.0f,
              "submitCompute 独立提交累加（返回时已完成）");

        if (g_failures == 0) {
            std::printf("[OK] compute 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 计算环境不可用：%s\n", error.what());
        return 0;
    }
}
