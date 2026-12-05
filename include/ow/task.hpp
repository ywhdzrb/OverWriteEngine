// 任务系统：固定大小线程池 + 任务提交 + 并行 for + 协助式等待。
// 职责：引擎层通用的并行执行设施；需要后台工作的模块经此提交，不自建线程
//       （例外：Jolt 物理内部线程池）。
// 设计：
//   - 等待是协助式的：调用线程在等待期间会从队列取任务执行，避免"等待者空转、
//     线程池饥饿"造成的死锁（如 worker 内嵌套 wait）
//   - 任务异常在边界捕获并记录日志，不向 worker 线程传播（崩溃隔离）；
//     parallelFor 的异常汇总后在调用线程重抛
//   - 线程池大小固定，运行期不伸缩；任务队列 FIFO，无优先级（大型管线需要时再加）
// 线程安全：全部公开接口可从任意线程调用。任务函数内部不得调用 wait/waitIdle
//           （队列无限嵌套会自等死锁）；任务函数之间不保证串行，共享数据自行同步。
// 生命周期：析构会先等全部已提交任务完成，再停止并 join worker。

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace ow {

class TaskScheduler;

// 任务句柄：轻量完成标志，可拷贝。空句柄视为已完成。
class TaskHandle {
public:
    TaskHandle() noexcept = default;

    // 任务是否已完成（acquire 语义：看到 true 即看到任务的全部副作用）
    [[nodiscard]] bool done() const noexcept;

private:
    friend class TaskScheduler;
    struct State {
        std::atomic<bool> done_{false};
    };
    std::shared_ptr<State> state_;
};

class TaskScheduler {
public:
    // thread_count = 0 时取 max(1, hardware_concurrency() - 1)，给调用线程保留一个核。
    explicit TaskScheduler(unsigned thread_count = 0);
    ~TaskScheduler();

    TaskScheduler(const TaskScheduler&) = delete;
    TaskScheduler& operator=(const TaskScheduler&) = delete;
    TaskScheduler(TaskScheduler&&) = delete;
    TaskScheduler& operator=(TaskScheduler&&) = delete;

    // 提交一个任务到队列并立即返回句柄。空函数提交后视为已完成。
    [[nodiscard]] TaskHandle submit(std::function<void()> task);

    // 阻塞直到句柄完成（期间协助执行队列任务）。
    void wait(const TaskHandle& handle);

    // 阻塞直到全部已提交任务完成（期间协助执行队列任务）。
    // 注意：等待期间新提交的任务也计入，返回时队列必为空且无任务在执行。
    void waitIdle();

    // 并行 for：把 [0, count) 按 grain 切块，在调用线程与线程池上分摊执行。
    // grain = 0 时按 4 倍线程数自动分块；grain >= count 时直接在当前线程执行。
    // 所有块完成后返回；任一块抛异常时，其余块继续执行完，随后在此重抛首个异常。
    // fn 的签名 void(size_t begin, size_t end)，[begin, end) 互不重叠且并集为 [0, count)。
    void parallelFor(std::size_t count,
                     std::function<void(std::size_t begin, std::size_t end)> fn,
                     std::size_t grain = 0);

    [[nodiscard]] unsigned threadCount() const noexcept;
    [[nodiscard]] std::size_t pendingCount() const noexcept;

private:
    void enqueue(std::function<void()> job);
    // 从队列取一个任务并执行；队列空返回 false
    bool tryRunOne();
    // 协助式等待：pred 为真前，反复取任务执行或短暂睡眠
    void waitFor(const std::function<bool()>& pred);
    void workerLoop();

    std::vector<std::thread> workers_;
    std::deque<std::function<void()>> queue_;
    mutable std::mutex mutex_;
    std::condition_variable queue_cv_;  // worker 等待新任务
    std::condition_variable done_cv_;   // 等待者感知任务完成/队列变化
    std::atomic<std::size_t> pending_{0};
    bool stopping_ = false;
};

} // namespace ow
