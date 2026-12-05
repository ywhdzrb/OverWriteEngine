// 异步资产加载器：后台线程 CPU 解析 + 主线程完成回调。
// 职责：把资产加载拆成"后台解析"与"主线程 GPU 上传/注册"两段，避免加载大资产卡主循环。
// 设计：
//   - work 在 TaskScheduler worker 线程执行，不得触碰 Device/Scene/AssetManager
//     （这些对象非线程安全）；只做文件读取、解码、解析等纯 CPU 工作
//   - complete 在调用 poll()/waitAll() 的线程（主线程）执行，异常以参数传入
//   - 完成回调按完成顺序执行（多 worker 时不保证提交顺序）
//   - 析构自动 waitAll，保证后台任务不悬挂；complete 捕获的引用须活得比加载器久
// 线程安全：submit/poll/waitAll 内部加锁；允许多线程提交，但 poll/waitAll 应单线程调用。
// 用法：
//   AsyncLoader loader(tasks);
//   auto image = std::make_shared<DecodedImage>();
//   loader.submit([image, path] { *image = decode(path); },
//                 [image, &assets](std::exception_ptr error) {
//                     if (!error) assets.add("tex", upload(image));
//                 });
//   while (running) { loader.poll(); ... }

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>

#include "ow/task.hpp"

namespace ow::asset {

class AsyncLoader {
public:
    using Work = std::function<void()>;
    using Complete = std::function<void(std::exception_ptr error)>;

    explicit AsyncLoader(TaskScheduler& scheduler);
    ~AsyncLoader();

    AsyncLoader(const AsyncLoader&) = delete;
    AsyncLoader& operator=(const AsyncLoader&) = delete;
    AsyncLoader(AsyncLoader&&) = delete;
    AsyncLoader& operator=(AsyncLoader&&) = delete;

    // 提交一个加载任务；空 work 直接以成功状态进入完成队列
    void submit(Work work, Complete complete);

    // 主线程：执行已完成的回调，返回本次执行的数量
    std::size_t poll();

    // 主线程：等待全部后台任务完成并执行全部回调（期间轮询）
    void waitAll();

    // 后台未完成任务数
    [[nodiscard]] std::size_t pendingCount() const noexcept;
    // 累计完成数（诊断/测试用）
    [[nodiscard]] std::size_t completedCount() const noexcept;

private:
    struct Request {
        Work work;
        Complete complete;
        std::exception_ptr error;
    };

    TaskScheduler& scheduler_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    // 已完成、等待主线程执行回调的请求（按提交顺序）
    std::deque<std::shared_ptr<Request>> ready_;
    std::size_t in_flight_ = 0;
    std::atomic<std::size_t> completed_{0};
};

} // namespace ow::asset
