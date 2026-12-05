// 任务系统自检：提交/等待、并行 for 完整性、异常隔离、嵌套协助、压力并发。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/task.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

} // namespace

int main() {
    // 1. 基本提交：任务执行、句柄完成、数据可见
    {
        ow::TaskScheduler tasks(4);
        check(tasks.threadCount() == 4, "显式线程数生效");

        std::atomic<int> counter{0};
        std::vector<ow::TaskHandle> handles;
        for (int i = 0; i < 100; ++i) {
            handles.push_back(tasks.submit([&counter] { counter.fetch_add(1); }));
        }
        for (const ow::TaskHandle& handle : handles) {
            tasks.wait(handle);
        }
        check(counter.load() == 100, "100 个任务全部执行");
        check(tasks.pendingCount() == 0, "全部完成时 pending 归零");
    }

    // 2. 空句柄视为完成；空任务提交立即完成
    {
        ow::TaskScheduler tasks(2);
        check(ow::TaskHandle{}.done(), "空句柄 done");
        const ow::TaskHandle empty = tasks.submit({});
        check(empty.done(), "空任务立即完成");
    }

    // 3. parallelFor：区间完整覆盖且互不重叠
    {
        ow::TaskScheduler tasks(4);
        constexpr std::size_t kCount = 10000;
        std::vector<std::atomic<int>> hits(kCount);
        tasks.parallelFor(kCount, [&hits](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                hits[i].fetch_add(1);
            }
        });
        bool all_once = true;
        for (const std::atomic<int>& hit : hits) {
            if (hit.load() != 1) {
                all_once = false;
                break;
            }
        }
        check(all_once, "每个元素恰好处理一次");

        // 非法区间（begin > end 或越界）检查：通过收集区间验证
        std::vector<std::pair<std::size_t, std::size_t>> ranges;
        std::mutex ranges_mutex;
        tasks.parallelFor(kCount, [&ranges, &ranges_mutex](std::size_t begin, std::size_t end) {
            const std::lock_guard lock(ranges_mutex);
            ranges.emplace_back(begin, end);
        }, 512);
        bool ranges_valid = !ranges.empty();
        for (const auto& [begin, end] : ranges) {
            if (begin >= end || end > kCount) {
                ranges_valid = false;
            }
        }
        check(ranges_valid, "分块区间合法");

        // count 为 0 与 1 的边界
        bool zero_called = false;
        tasks.parallelFor(0, [&zero_called](std::size_t, std::size_t) { zero_called = true; });
        check(!zero_called, "count=0 不调用");
        bool one_called = false;
        tasks.parallelFor(1, [&one_called](std::size_t begin, std::size_t end) {
            one_called = (begin == 0 && end == 1);
        });
        check(one_called, "count=1 覆盖完整区间");
    }

    // 4. parallelFor 确实用了多个线程（弱验证：线程 id 集合大于 1）
    {
        ow::TaskScheduler tasks(4);
        std::mutex ids_mutex;
        std::vector<std::thread::id> ids;
        tasks.parallelFor(2000, [&ids, &ids_mutex](std::size_t, std::size_t) {
            const std::thread::id id = std::this_thread::get_id();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            const std::lock_guard lock(ids_mutex);
            ids.push_back(id);
        }, 8);
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        check(ids.size() > 1, "parallelFor 使用了多个线程");
    }

    // 5. 任务异常不崩溃、不影响后续任务
    {
        ow::TaskScheduler tasks(2);
        std::atomic<int> after{0};
        const ow::TaskHandle bad = tasks.submit([] { throw std::runtime_error("刻意异常"); });
        const ow::TaskHandle good = tasks.submit([&after] { after.fetch_add(1); });
        tasks.wait(bad);
        tasks.wait(good);
        check(bad.done() && good.done(), "异常任务与正常任务都完成");
        check(after.load() == 1, "异常之后的任务仍然执行");
    }

    // 6. parallelFor 异常：全部块跑完后在调用线程重抛
    {
        ow::TaskScheduler tasks(4);
        std::atomic<int> finished{0};
        bool caught = false;
        try {
            tasks.parallelFor(64, [&finished](std::size_t begin, std::size_t) {
                std::this_thread::sleep_for(std::chrono::microseconds(50));
                finished.fetch_add(1);
                if (begin == 0) {
                    throw std::runtime_error("块异常");
                }
            }, 4);
        } catch (const std::runtime_error&) {
            caught = true;
        }
        check(caught, "parallelFor 异常传播到调用线程");
        check(finished.load() == 16, "异常时其余块仍执行完毕");
    }

    // 7. 嵌套：worker 内的任务再提交并等待（协助式等待防饥饿）
    {
        ow::TaskScheduler tasks(1);
        std::atomic<int> inner_done{0};
        const ow::TaskHandle outer = tasks.submit([&tasks, &inner_done] {
            const ow::TaskHandle inner = tasks.submit([&inner_done] { inner_done.fetch_add(1); });
            tasks.wait(inner);
        });
        tasks.wait(outer);
        check(inner_done.load() == 1, "worker 内嵌套任务完成");
    }

    // 8. 嵌套 parallelFor（内层 grain=1，按元素计数）
    {
        ow::TaskScheduler tasks(3);
        std::atomic<int> total{0};
        tasks.parallelFor(8, [&tasks, &total](std::size_t, std::size_t) {
            tasks.parallelFor(16, [&total](std::size_t, std::size_t) { total.fetch_add(1); }, 1);
        });
        check(total.load() == 8 * 16, "嵌套 parallelFor 完整执行");
    }

    // 9. waitIdle 清空队列；任务副作用在返回后可见（普通 int + 原子观测）
    {
        ow::TaskScheduler tasks(4);
        std::atomic<int> counter{0};
        for (int i = 0; i < 500; ++i) {
            (void)tasks.submit([&counter] { counter.fetch_add(1); });
        }
        tasks.waitIdle();
        check(counter.load() == 500, "waitIdle 后全部执行");
        check(tasks.pendingCount() == 0, "waitIdle 后 pending 归零");
    }

    // 10. 析构排空：未等待的任务在析构前执行完
    {
        std::atomic<int> counter{0};
        {
            ow::TaskScheduler tasks(4);
            for (int i = 0; i < 100; ++i) {
                (void)tasks.submit([&counter] {
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
                    counter.fetch_add(1);
                });
            }
        }
        check(counter.load() == 100, "析构等待全部任务完成");
    }

    // 11. 压力：多线程并发提交，计数不丢不重
    {
        ow::TaskScheduler tasks(8);
        std::atomic<int> counter{0};
        constexpr int kProducers = 4;
        constexpr int kPerProducer = 1000;
        std::vector<std::thread> producers;
        producers.reserve(kProducers);
        for (int p = 0; p < kProducers; ++p) {
            producers.emplace_back([&tasks, &counter] {
                for (int i = 0; i < kPerProducer; ++i) {
                    (void)tasks.submit([&counter] { counter.fetch_add(1); });
                }
            });
        }
        for (std::thread& producer : producers) {
            producer.join();
        }
        tasks.waitIdle();
        check(counter.load() == kProducers * kPerProducer, "并发提交计数正确");
    }

    // 12. 手工 grain：块数与预期一致
    {
        ow::TaskScheduler tasks(4);
        std::atomic<int> blocks{0};
        tasks.parallelFor(100, [&blocks](std::size_t, std::size_t) { blocks.fetch_add(1); }, 10);
        check(blocks.load() == 10, "grain=10 时 100 个元素分 10 块");
    }

    if (g_failures == 0) {
        std::printf("[OK] task 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
