// 热重载实现：文件时间戳检查、后台构建提交、主线程应用与失败回滚。

#include "ow/asset/hot_reloader.hpp"

#include <exception>
#include <utility>

#include "ow/asset/async_loader.hpp"
#include "ow/log.hpp"
#include "ow/task.hpp"

namespace ow::asset {

HotReloader::HotReloader(TaskScheduler& scheduler)
    : loader_(std::make_unique<AsyncLoader>(scheduler)) {}

HotReloader::~HotReloader() = default;  // loader_ 先析构：waitAll 执行完回调

void HotReloader::watch(std::string path, BuildFn build, ApplyFn apply) {
    auto watch = std::make_unique<Watch>();
    watch->path_ = std::move(path);
    watch->build_ = std::move(build);
    watch->apply_ = std::move(apply);
    std::error_code error;
    const auto mtime = std::filesystem::last_write_time(watch->path_, error);
    if (!error) {
        watch->last_write_ = mtime;
        watch->valid_ = true;
    }
    watches_.push_back(std::move(watch));
}

void HotReloader::poll() {
    loader_->poll();

    for (const std::unique_ptr<Watch>& watch : watches_) {
        if (watch->building_) {
            continue;
        }
        std::error_code error;
        const auto mtime = std::filesystem::last_write_time(watch->path_, error);
        if (error) {
            // 文件暂时缺失（保存中/删除）：保持状态，恢复后首次有效时间戳重新建立
            watch->valid_ = false;
            continue;
        }
        if (!watch->valid_) {
            watch->last_write_ = mtime;
            watch->valid_ = true;
            continue;
        }
        if (mtime > watch->last_write_) {
            watch->last_write_ = mtime;
            watch->building_ = true;
            submitBuild(watch.get());
        }
    }
}

void HotReloader::waitAll() {
    loader_->waitAll();
}

std::size_t HotReloader::watchCount() const noexcept {
    return watches_.size();
}

std::size_t HotReloader::pendingCount() const noexcept {
    return loader_ == nullptr ? 0 : loader_->pendingCount();
}

void HotReloader::submitBuild(Watch* watch) {
    // 结果经共享指针从后台传回主线程应用回调
    auto result = std::make_shared<std::shared_ptr<void>>();
    loader_->submit(
        [watch, result] {
            *result = watch->build_ ? watch->build_() : nullptr;
        },
        [watch, result](std::exception_ptr error) {
            watch->building_ = false;
            if (error) {
                OW_LOG_ERROR("热重载构建失败，保留旧资产：{}", watch->path_);
                return;
            }
            if (!*result) {
                OW_LOG_WARN("热重载构建返回空，保留旧资产：{}", watch->path_);
                return;
            }
            if (watch->apply_ && !watch->apply_(*result)) {
                OW_LOG_WARN("热重载应用被拒绝，保留旧资产：{}", watch->path_);
                return;
            }
            OW_LOG_INFO("热重载完成：{}", watch->path_);
        });
}

} // namespace ow::asset
