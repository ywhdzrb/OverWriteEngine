// 异步资产加载器自检：提交/轮询、并发完整性、异常隔离、析构排空、重入提交。
// 运行方式：ctest --test-dir build -R test_async_loader --output-on-failure

#include <ow/asset/async_loader.hpp>
#include <ow/task.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <thread>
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
    // 1. 基础：后台生产、主线程消费
    {
        ow::TaskScheduler tasks(3);
        ow::asset::AsyncLoader loader(tasks);
        int produced = 0;
        int consumed = 0;
        loader.submit([&produced] { produced = 42; },
                      [&consumed](std::exception_ptr error) {
                          if (!error) {
                              consumed = 1;
                          }
                      });
        loader.waitAll();
        check(produced == 42, "后台任务执行");
        check(consumed == 1, "完成回调在主线程执行");
        check(loader.pendingCount() == 0, "完成后在途计数归零");
        check(loader.completedCount() == 1, "完成计数");
    }

    // 2. 并发完整性：200 个任务全部完成且回调只执行一次
    {
        ow::TaskScheduler tasks(4);
        ow::asset::AsyncLoader loader(tasks);
        constexpr int kCount = 200;
        std::vector<int> slots(kCount, 0);
        std::atomic<int> callbacks{0};
        for (int i = 0; i < kCount; ++i) {
            auto slot = std::make_shared<int>(i);
            loader.submit([slot, &slots] { slots[static_cast<std::size_t>(*slot)] = *slot + 1; },
                          [&callbacks](std::exception_ptr error) {
                              if (!error) {
                                  callbacks.fetch_add(1);
                              }
                          });
        }
        loader.waitAll();
        bool all_filled = true;
        for (int i = 0; i < kCount; ++i) {
            if (slots[static_cast<std::size_t>(i)] != i + 1) {
                all_filled = false;
            }
        }
        check(all_filled, "200 个任务结果完整");
        check(callbacks.load() == kCount, "200 个回调各执行一次");
    }

    // 3. 后台异常：传入完成回调，不崩溃
    {
        ow::TaskScheduler tasks(2);
        ow::asset::AsyncLoader loader(tasks);
        bool got_error = false;
        loader.submit([] { throw std::runtime_error("解析失败"); },
                      [&got_error](std::exception_ptr error) { got_error = error != nullptr; });
        loader.waitAll();
        check(got_error, "后台异常传递给完成回调");

        // 异常任务之后的任务仍正常
        int value = 0;
        loader.submit([&value] { value = 7; }, [](std::exception_ptr) {});
        loader.waitAll();
        check(value == 7, "异常不影响后续任务");
    }

    // 4. 完成回调抛异常：不打断轮询，其余回调继续
    {
        ow::TaskScheduler tasks(2);
        ow::asset::AsyncLoader loader(tasks);
        std::atomic<int> executed{0};
        for (int i = 0; i < 3; ++i) {
            loader.submit([] {},
                          [&executed, i](std::exception_ptr) {
                              executed.fetch_add(1);
                              if (i == 0) {
                                  throw std::runtime_error("回调异常");
                              }
                          });
        }
        loader.waitAll();
        check(executed.load() == 3, "回调异常后其余回调继续执行");
    }

    // 5. 析构排空：未轮询的完成回调在析构时执行
    {
        ow::TaskScheduler tasks(3);
        std::atomic<int> counter{0};
        {
            ow::asset::AsyncLoader loader(tasks);
            for (int i = 0; i < 50; ++i) {
                loader.submit([] { std::this_thread::sleep_for(std::chrono::microseconds(100)); },
                              [&counter](std::exception_ptr) { counter.fetch_add(1); });
            }
        }
        check(counter.load() == 50, "析构等待全部任务并执行回调");
    }

    // 6. 空任务：立即进入完成队列，不占后台线程
    {
        ow::TaskScheduler tasks(1);
        ow::asset::AsyncLoader loader(tasks);
        std::atomic<int> callbacks{0};
        loader.submit({}, [&callbacks](std::exception_ptr error) {
            if (!error) {
                callbacks.fetch_add(1);
            }
        });
        check(loader.pendingCount() == 0, "空任务不占在途计数");
        loader.poll();
        check(callbacks.load() == 1, "空任务回调执行");
    }

    // 7. 完成回调内嵌套提交（重入）：waitAll 能收敛
    {
        ow::TaskScheduler tasks(2);
        ow::asset::AsyncLoader loader(tasks);
        std::atomic<int> executed{0};
        loader.submit([] {}, [&loader, &executed](std::exception_ptr) {
            executed.fetch_add(1);
            loader.submit([] {}, [&executed](std::exception_ptr) { executed.fetch_add(1); });
        });
        loader.waitAll();
        check(executed.load() == 2, "回调内嵌套提交完成");
    }

    // 8. 多线程提交：计数正确
    {
        ow::TaskScheduler tasks(4);
        ow::asset::AsyncLoader loader(tasks);
        std::atomic<int> callbacks{0};
        constexpr int kProducers = 4;
        constexpr int kPerProducer = 50;
        std::vector<std::thread> producers;
        for (int p = 0; p < kProducers; ++p) {
            producers.emplace_back([&loader, &callbacks] {
                for (int i = 0; i < kPerProducer; ++i) {
                    loader.submit([] {}, [&callbacks](std::exception_ptr) {
                        callbacks.fetch_add(1);
                    });
                }
            });
        }
        for (std::thread& producer : producers) {
            producer.join();
        }
        loader.waitAll();
        check(callbacks.load() == kProducers * kPerProducer, "多线程提交全部完成");
        check(loader.completedCount() == kProducers * kPerProducer, "多线程完成计数");
    }

    if (g_failures == 0) {
        std::printf("[OK] async_loader 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
