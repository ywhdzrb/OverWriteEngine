// 异步资产加载器实现：TaskScheduler 提交、完成队列、主线程回调。

#include "ow/asset/async_loader.hpp"

#include <chrono>
#include <utility>

#include "ow/log.hpp"

namespace ow::asset {

AsyncLoader::AsyncLoader(TaskScheduler& scheduler) : scheduler_(scheduler) {}

AsyncLoader::~AsyncLoader() {
    // 等待在途任务并执行完回调：回调可能仍在使用调用方资源
    waitAll();
}

void AsyncLoader::submit(Work work, Complete complete) {
    auto request = std::make_shared<Request>();
    request->work = std::move(work);
    request->complete = std::move(complete);

    {
        const std::lock_guard lock(mutex_);
        ++in_flight_;
    }

    // 空任务直接完成：仍走完成队列，保持回调顺序语义
    if (!request->work) {
        const std::lock_guard lock(mutex_);
        ready_.push_back(request);
        --in_flight_;
        cv_.notify_all();
        completed_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    // 句柄有意丢弃：完成状态由 in_flight_/ready_ 自行跟踪，无需等待
    [[maybe_unused]] const TaskHandle handle = scheduler_.submit([this, request] {
        try {
            request->work();
        } catch (...) {
            request->error = std::current_exception();
        }
        {
            const std::lock_guard lock(mutex_);
            ready_.push_back(request);
            --in_flight_;
            // 计数与"完成"同一临界区发布：waitAll 返回时 completed 必然已更新
            completed_.fetch_add(1, std::memory_order_relaxed);
        }
        cv_.notify_all();
    });
}

std::size_t AsyncLoader::poll() {
    std::deque<std::shared_ptr<Request>> batch;
    {
        const std::lock_guard lock(mutex_);
        batch.swap(ready_);
    }
    for (const std::shared_ptr<Request>& request : batch) {
        if (!request->complete) {
            continue;
        }
        try {
            request->complete(request->error);
        } catch (const std::exception& error) {
            OW_LOG_ERROR("资产完成回调异常: {}", error.what());
        } catch (...) {
            OW_LOG_ERROR("资产完成回调异常: 未知类型");
        }
    }
    return batch.size();
}

void AsyncLoader::waitAll() {
    // 循环直到"无在途任务且无待执行回调"：回调内可能再提交新任务，
    // 因此在同一循环里先执行回调、再检查双条件，最后执行的 poll 也要覆盖
    for (;;) {
        poll();
        {
            std::unique_lock lock(mutex_);
            if (in_flight_ == 0 && ready_.empty()) {
                break;
            }
            // 1ms 兜底轮询；正常由 worker 的 notify_all 唤醒
            cv_.wait_for(lock, std::chrono::milliseconds(1));
        }
    }
}

std::size_t AsyncLoader::pendingCount() const noexcept {
    const std::lock_guard lock(mutex_);
    return in_flight_;
}

std::size_t AsyncLoader::completedCount() const noexcept {
    return completed_.load(std::memory_order_relaxed);
}

} // namespace ow::asset
