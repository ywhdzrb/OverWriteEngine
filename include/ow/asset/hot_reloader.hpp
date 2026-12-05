// 文件热重载：mtime 轮询 → 后台构建 → 主线程应用（失败保留旧资产）。
// 职责：资产/着色器/配置等文件的运行时替换基础设施。
// 设计：
//   - 轮询文件修改时间（跨平台、无额外依赖；编辑器可主动调 poll）
//   - build 在 AsyncLoader 后台线程执行（纯 CPU 解析），apply 在主线程执行
//   - 构建抛异常或返回空 → 不调用 apply，旧资产保留（自动回滚）
//   - apply 返回 false 表示调用方拒绝替换（如新资产校验失败），旧资产保留
//   - 同一文件在构建期间不重复触发（building_ 标记）
// 线程安全：watch/poll/waitAll 应在主线程调用；内部任务由 AsyncLoader 调度。
// 生命周期：析构自动 waitAll；watch 的 build/apply 捕获的引用须活得比热重载器久。

#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ow {
class TaskScheduler;
}

namespace ow::asset {

class AsyncLoader;

class HotReloader {
public:
    // build 在后台线程：返回新资产（空指针 = 失败）；apply 在主线程：返回是否接受替换
    using BuildFn = std::function<std::shared_ptr<void>()>;
    using ApplyFn = std::function<bool(std::shared_ptr<void>)>;

    explicit HotReloader(TaskScheduler& scheduler);
    ~HotReloader();

    HotReloader(const HotReloader&) = delete;
    HotReloader& operator=(const HotReloader&) = delete;
    HotReloader(HotReloader&&) = delete;
    HotReloader& operator=(HotReloader&&) = delete;

    // 注册监听：记录当前 mtime，之后仅文件变化时触发
    void watch(std::string path, BuildFn build, ApplyFn apply);

    // 主线程：执行已完成的替换，并检查文件变化提交新任务
    void poll();

    // 主线程：等待在途构建并执行全部替换
    void waitAll();

    [[nodiscard]] std::size_t watchCount() const noexcept;
    [[nodiscard]] std::size_t pendingCount() const noexcept;

private:
    struct Watch {
        std::string path_;
        std::filesystem::file_time_type last_write_{};
        BuildFn build_;
        ApplyFn apply_;
        bool valid_ = false;     // 记录过有效 mtime
        bool building_ = false;  // 构建任务在途
    };

    void submitBuild(Watch* watch);

    // watches_ 先声明、loader_ 后声明：析构逆序时 loader_ 先排空任务，watch 数据仍存活
    std::vector<std::unique_ptr<Watch>> watches_;
    std::unique_ptr<AsyncLoader> loader_;
};

} // namespace ow::asset
