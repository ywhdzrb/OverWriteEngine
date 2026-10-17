// 插件注册表与接线助手实现。
// 关键约束：注册发生在静态初始化期（跨 TU 顺序不确定），所有全局状态必须经
// 函数内静态（Meyers singleton）访问，且注册路径不做可能抛出的日志输出。

#include "ow/plugin/plugin.hpp"

#include <algorithm>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "ow/log.hpp"

namespace ow::plugin {
namespace {

struct Entry {
    const char* name_;
    std::unique_ptr<Module> (*factory_)();
};

struct Storage {
    std::vector<Entry> entries_;
    std::vector<const char*> rejected_names_;  // 重名被拒；静态期不能安全打日志，延迟告警
};

// 函数内静态：规避静态初始化顺序问题（SIOF）
Storage& storage() {
    static Storage instance;
    return instance;
}

// 异常隔离执行器：记录日志，不传播
template <typename F>
bool runSafely(const char* phase, F&& action) {
    try {
        action();
        return true;
    } catch (const std::exception& exception) {
        OW_LOG_ERROR("插件 {} 异常：{}", phase, exception.what());
    } catch (...) {
        OW_LOG_ERROR("插件 {} 异常（未知类型）", phase);
    }
    return false;
}

} // namespace

bool Registry::add(const char* name, Factory factory) noexcept {
    try {
        Storage& s = storage();
        for (const Entry& entry : s.entries_) {
            if (std::string_view(entry.name_) == name) {
                s.rejected_names_.push_back(name);
                return false;
            }
        }
        s.entries_.push_back(Entry{name, factory});
        return true;
    } catch (...) {
        return false;  // 注册期内存不足：视为注册失败
    }
}

std::vector<std::unique_ptr<Module>> Registry::createAll() {
    Storage& s = storage();

    // 静态初始化期不能安全打日志：重名诊断延迟到这里统一输出
    for (const char* name : s.rejected_names_) {
        OW_LOG_WARN("插件重名被拒：{}（保留先注册的同名插件）", name);
    }

    std::vector<Entry> sorted = s.entries_;
    std::sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
        return std::string_view(a.name_) < std::string_view(b.name_);
    });

    std::vector<std::unique_ptr<Module>> modules;
    modules.reserve(sorted.size());
    for (const Entry& entry : sorted) {
        try {
            modules.push_back(entry.factory_());
        } catch (const std::exception& exception) {
            OW_LOG_ERROR("插件实例化失败 {}：{}", entry.name_, exception.what());
        } catch (...) {
            OW_LOG_ERROR("插件实例化失败 {}", entry.name_);
        }
    }
    return modules;
}

std::vector<const char*> Registry::registeredNames() {
    Storage& s = storage();
    std::vector<const char*> names;
    names.reserve(s.entries_.size());
    for (const Entry& entry : s.entries_) {
        names.push_back(entry.name_);
    }
    std::sort(names.begin(), names.end(), [](const char* a, const char* b) {
        return std::string_view(a) < std::string_view(b);
    });
    return names;
}

PluginHost::PluginHost(const Context& context) : context_(context) {}

PluginHost::~PluginHost() {
    try {
        stop();
    } catch (...) {
    }
}

void PluginHost::start() {
    if (started_) {
        return;
    }
    auto modules = Registry::createAll();
    for (auto& module : modules) {
        const bool started_ok = runSafely("onStart", [&] { module->onStart(context_); });
        if (started_ok) {
            modules_.push_back(std::move(module));
        }
        // 失败：不调用 onStop（约定：onStart 失败 = 未启动），unique_ptr 在此处析构清理
    }
    started_ = true;
    OW_LOG_INFO("插件启动完成：{} 个模块", modules_.size());
}

void PluginHost::update(float delta_seconds) {
    for (auto& module : modules_) {
        runSafely("onUpdate", [&] { module->onUpdate(context_, delta_seconds); });
    }
}

void PluginHost::stop() {
    if (!started_) {
        return;
    }
    for (auto it = modules_.rbegin(); it != modules_.rend(); ++it) {
        runSafely("onStop", [&] { (*it)->onStop(context_); });
    }
    modules_.clear();
    started_ = false;
    OW_LOG_INFO("插件全部关闭");
}

} // namespace ow::plugin
