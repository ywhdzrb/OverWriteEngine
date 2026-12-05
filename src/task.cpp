// 任务系统实现：线程池调度、协助式等待、并行 for。
// 依赖：标准库线程设施 + 日志（异常记录）。

#include "ow/task.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

#include "ow/log.hpp"

namespace ow {

bool TaskHandle::done() const noexcept {
    return !state_ || state_->done_.load(std::memory_order_acquire);
}

TaskScheduler::TaskScheduler(unsigned thread_count) {
    if (thread_count == 0) {
        const unsigned hardware = std::thread::hardware_concurrency();
        thread_count = hardware > 1 ? hardware - 1 : 1;
    }
    workers_.reserve(thread_count);
    for (unsigned i = 0; i < thread_count; ++i) {
        workers_.emplace_back([this] { workerLoop(); });
    }
}

TaskScheduler::~TaskScheduler() {
    // 先执行完已提交的任务：任务可能仍在使用调用方的资源
    waitIdle();
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    queue_cv_.notify_all();
    for (std::thread& worker : workers_) {
        worker.join();
    }
}

TaskHandle TaskScheduler::submit(std::function<void()> task) {
    TaskHandle handle;
    handle.state_ = std::make_shared<TaskHandle::State>();
    if (!task) {
        handle.state_->done_.store(true, std::memory_order_release);
        return handle;
    }

    pending_.fetch_add(1, std::memory_order_acq_rel);
    enqueue([this, task = std::move(task), state = handle.state_] {
        try {
            task();
        } catch (const std::exception& error) {
            OW_LOG_ERROR("任务执行异常: {}", error.what());
        } catch (...) {
            OW_LOG_ERROR("任务执行异常: 未知类型");
        }
        // 副作用已完成，先发布完成标志再递减计数：
        // wait(handle) 看到 done 即可安全读任务写入的数据
        state->done_.store(true, std::memory_order_release);
        pending_.fetch_sub(1, std::memory_order_acq_rel);
        done_cv_.notify_all();
        queue_cv_.notify_all();
    });
    return handle;
}

void TaskScheduler::wait(const TaskHandle& handle) {
    waitFor([&handle] { return handle.done(); });
}

void TaskScheduler::waitIdle() {
    waitFor([this] { return pending_.load(std::memory_order_acquire) == 0; });
}

void TaskScheduler::parallelFor(std::size_t count,
                                std::function<void(std::size_t, std::size_t)> fn,
                                std::size_t grain) {
    if (count == 0 || !fn) {
        return;
    }
    if (grain == 0) {
        // 每线程约 4 块，平衡负载与调度开销
        grain = std::max<std::size_t>(1, count / (static_cast<std::size_t>(threadCount()) * 4));
    }
    if (grain >= count) {
        fn(0, count);
        return;
    }

    const std::size_t chunks = (count + grain - 1) / grain;
    struct Shared {
        std::atomic<std::size_t> next{0};
        std::atomic<std::size_t> done{0};
        std::mutex error_mutex;
        std::exception_ptr error;
    };
    auto shared = std::make_shared<Shared>();

    // 取块循环：线程池任务与调用线程执行同一个循环，谁先取到算谁的
    const auto runChunks = [this, shared, count, grain, chunks, &fn] {
        for (;;) {
            const std::size_t index = shared->next.fetch_add(1, std::memory_order_relaxed);
            if (index >= chunks) {
                return;
            }
            const std::size_t begin = index * grain;
            const std::size_t end = std::min(begin + grain, count);
            try {
                fn(begin, end);
            } catch (...) {
                const std::lock_guard lock(shared->error_mutex);
                if (!shared->error) {
                    shared->error = std::current_exception();
                }
            }
            shared->done.fetch_add(1, std::memory_order_acq_rel);
            done_cv_.notify_all();
        }
    };

    // 线程池只承担至多 chunks-1 个取块循环，至少留一块给调用线程
    const std::size_t helper_count =
        std::min<std::size_t>(static_cast<std::size_t>(threadCount()), chunks - 1);
    for (std::size_t i = 0; i < helper_count; ++i) {
        pending_.fetch_add(1, std::memory_order_acq_rel);
        enqueue([this, runChunks] {
            try {
                runChunks();
            } catch (...) {
                OW_LOG_ERROR("并行 for 分块循环异常退出");
            }
            pending_.fetch_sub(1, std::memory_order_acq_rel);
            done_cv_.notify_all();
            queue_cv_.notify_all();
        });
    }

    // 调用线程自己也参与取块；随后协助式等待全部块完成
    runChunks();
    waitFor([&shared, chunks] {
        return shared->done.load(std::memory_order_acquire) == chunks;
    });

    if (shared->error) {
        std::rethrow_exception(shared->error);
    }
}

unsigned TaskScheduler::threadCount() const noexcept {
    return static_cast<unsigned>(workers_.size());
}

std::size_t TaskScheduler::pendingCount() const noexcept {
    return pending_.load(std::memory_order_acquire);
}

void TaskScheduler::enqueue(std::function<void()> job) {
    {
        const std::lock_guard lock(mutex_);
        queue_.push_back(std::move(job));
    }
    queue_cv_.notify_one();
}

bool TaskScheduler::tryRunOne() {
    std::function<void()> job;
    {
        const std::lock_guard lock(mutex_);
        if (queue_.empty()) {
            return false;
        }
        job = std::move(queue_.front());
        queue_.pop_front();
    }
    job();
    return true;
}

void TaskScheduler::waitFor(const std::function<bool()>& pred) {
    while (!pred()) {
        if (!tryRunOne()) {
            std::unique_lock lock(mutex_);
            // 1ms 兜底：任务完成通知与队列变化通知已经覆盖常态，轮询只防极端丢失唤醒
            done_cv_.wait_for(lock, std::chrono::milliseconds(1),
                              [&] { return stopping_ || !queue_.empty() || pred(); });
        }
    }
}

void TaskScheduler::workerLoop() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock lock(mutex_);
            queue_cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_ && queue_.empty()) {
                // 只在停止且队列空时退出；停止时队列还有任务则继续清空
                return;
            }
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        try {
            job();
        } catch (const std::exception& error) {
            // 兜底：任务包装内部已捕获，这里防止异常逃逸终止进程
            OW_LOG_ERROR("worker 捕获未处理任务异常: {}", error.what());
        } catch (...) {
            OW_LOG_ERROR("worker 捕获未处理任务异常: 未知类型");
        }
    }
}

} // namespace ow
