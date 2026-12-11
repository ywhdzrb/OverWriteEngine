// GPU 深度排序测试：升序/降序结果与 CPU 排序一致，支持非 2 的幂数量。

#include <algorithm>
#include <cstdio>
#include <numeric>
#include <random>
#include <vector>

#include <ow/gfx/platform.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include "gpu_sort.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

std::vector<std::uint32_t> cpuOrder(const std::vector<float>& depths, bool descending) {
    std::vector<std::uint32_t> order(depths.size());
    std::iota(order.begin(), order.end(), 0U);
    std::stable_sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
        return descending ? depths[a] > depths[b] : depths[a] < depths[b];
    });
    return order;
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW GPU 排序测试", 16, 16);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    gpu_sort::DepthSorter sorter(*device, 2048);
    check(sorter.capacity() == 2048, "容量为 2048");

    std::mt19937 random(12345U);
    std::uniform_real_distribution<float> distribution(0.0f, 100.0f);
    std::vector<float> depths(2048);
    for (float& depth : depths) {
        depth = distribution(random);
    }

    std::vector<std::uint32_t> order;
    check(sorter.sort(depths, false, order), "升序排序执行成功");
    check(order == cpuOrder(depths, false), "升序结果与 CPU 一致");

    check(sorter.sort(depths, true, order), "降序排序执行成功");
    check(order == cpuOrder(depths, true), "降序结果与 CPU 一致");

    // 非 2 的幂：100 个元素，补零项必须被剔除
    depths.resize(100);
    check(sorter.sort(depths, false, order), "非 2 的幂排序执行成功");
    check(order.size() == 100, "返回 100 个有效索引");
    check(order == cpuOrder(depths, false), "非 2 的幂结果与 CPU 一致");

    // record/readback 分离路径
    bool recorded = false;
    if (device->beginFrame()) {
        recorded = sorter.record(device->commandList(), depths, true);
        device->endFrame();
    }
    check(recorded, "record 成功");
    device->waitIdle();
    check(sorter.readback(*device, order), "readback 成功");
    check(order == cpuOrder(depths, true), "record/readback 降序一致");

    check(device->validationErrorCount() == 0, "GPU 排序无验证错误");

    if (g_failures == 0) {
        std::printf("[OK] GPU 深度排序：升序/降序/部分填充\n");
        return 0;
    }
    return 1;
}
