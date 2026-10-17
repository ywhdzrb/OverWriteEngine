// OverWriteEngine 生命周期系统实现：SystemManager 的启动/关闭编排。
// 详细契约见头文件；本文件只承载不适合内联在头中的非模板逻辑。

#include "ow/life.hpp"

#include <exception>

namespace ow::life {

SystemManager::~SystemManager() {
    if (started_) {
        // 析构不允许抛异常：尽力关闭，异常吞掉
        try {
            stop();
        } catch (...) {
        }
    }
}

bool SystemManager::started() const noexcept {
    return started_;
}

void SystemManager::start() {
    assert(!started_ && "SystemManager: 重复 start");
    if (started_) {
        throw std::logic_error("SystemManager: 重复 start");
    }

    std::size_t started_count = 0;
    try {
        for (auto& entry : entries_) {
            entry->start();
            ++started_count;
        }
    } catch (...) {
        // 启动失败：逆序回滚已启动的系统；回滚中的异常吞掉（原异常才是根因），再传播原异常
        for (std::size_t i = started_count; i > 0; --i) {
            try {
                entries_[i - 1]->stop();
            } catch (...) {
            }
        }
        throw;
    }
    started_ = true;
}

void SystemManager::stop() {
    if (!started_) {
        return;
    }

    // 尽力关闭全部系统：记录第一个异常，等其余系统都关闭完成后重抛
    std::exception_ptr first_error;
    for (std::size_t i = entries_.size(); i > 0; --i) {
        try {
            entries_[i - 1]->stop();
        } catch (...) {
            if (!first_error) {
                first_error = std::current_exception();
            }
        }
    }
    started_ = false;

    if (first_error) {
        std::rethrow_exception(first_error);
    }
}

} // namespace ow::life
