// OverWriteEngine 日志系统实现。
// 职责：过滤状态、控制台（stdout/stderr 分级）+ 文件输出、时间戳与颜色的渲染。
// 线程安全：过滤阈值用原子量无锁读取；输出写入经互斥锁串行化。
// 平台：POSIX（localtime_r / isatty / fileno），跨平台适配在移植时处理。

#include "ow/log.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>

#include <unistd.h>

namespace ow::log {
namespace {

// 日志系统全局状态（进程内单例，延迟构造）
struct State {
    std::atomic<Level> threshold_{Level::Info};  // 过滤阈值，热路径无锁读取
    std::atomic<bool> console_enabled_{true};    // 控制台输出开关
    std::mutex mutex_;                           // 串行化文件句柄的打开/关闭与写入
    std::FILE* file_ = nullptr;                  // 当前日志文件句柄，可为空

    // 进程退出时兜底关闭文件；此时已无并发写入，无需加锁
    ~State() {
        if (file_) {
            std::fclose(file_);
        }
    }
};

State& state() {
    static State instance;
    return instance;
}

// 级别对应的控制台 ANSI 颜色（仅级别标签着色，消息保持默认色）
const char* levelColor(Level level) noexcept {
    switch (level) {
        case Level::Trace:
            return "\x1b[90m";  // 灰
        case Level::Debug:
            return "\x1b[36m";  // 青
        case Level::Info:
            return "\x1b[32m";  // 绿
        case Level::Warn:
            return "\x1b[33m";  // 黄
        case Level::Error:
            return "\x1b[31m";  // 红
        case Level::Fatal:
            return "\x1b[91m";  // 亮红
    }
    return "";
}

// 标准流是否连接终端：重定向/管道场景下输出纯文本，避免转义码污染文件
bool isTty(std::FILE* stream) noexcept {
    return ::isatty(::fileno(stream)) != 0;
}

// 取路径最后一段文件名（source_location.file_name 可能是完整路径）
std::string_view baseName(std::string_view path) noexcept {
    const auto pos = path.find_last_of('/');
    return pos == std::string_view::npos ? path : path.substr(pos + 1);
}

// 生成本地时间戳 "YYYY-MM-DD HH:MM:SS.mmm"
std::string currentTimestamp() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;

    const std::time_t t = system_clock::to_time_t(now);
    std::tm tm_buf{};
    localtime_r(&t, &tm_buf);

    char sec_buf[32];
    std::strftime(sec_buf, sizeof(sec_buf), "%Y-%m-%d %H:%M:%S", &tm_buf);

    return std::format("{}.{:03d}", sec_buf, static_cast<int>(ms.count()));
}

} // namespace

std::string_view levelName(Level level) noexcept {
    switch (level) {
        case Level::Trace:
            return "TRACE";
        case Level::Debug:
            return "DEBUG";
        case Level::Info:
            return "INFO";
        case Level::Warn:
            return "WARN";
        case Level::Error:
            return "ERROR";
        case Level::Fatal:
            return "FATAL";
    }
    return "UNKNOWN";
}

void setLevel(Level level) noexcept {
    state().threshold_.store(level, std::memory_order_relaxed);
}

void setConsoleEnabled(bool enabled) noexcept {
    state().console_enabled_.store(enabled, std::memory_order_relaxed);
}

bool setLogFile(std::string_view path) {
    // 先打开新文件再替换：失败时现有输出状态保持不变
    const std::string owned(path);
    std::FILE* opened = std::fopen(owned.c_str(), "a");
    if (opened == nullptr) {
        return false;
    }

    State& s = state();
    std::lock_guard lock(s.mutex_);
    if (s.file_ != nullptr) {
        std::fclose(s.file_);
    }
    s.file_ = opened;
    return true;
}

namespace detail {

Level threshold() noexcept {
    return state().threshold_.load(std::memory_order_relaxed);
}

void logLine(Level level, std::string_view message, const std::source_location& location) noexcept {
    try {
        State& s = state();

        const std::string timestamp = currentTimestamp();
        const std::string_view level_text = levelName(level);
        const std::string location_text =
            std::format("[{}:{}]", baseName(location.file_name()), location.line());

        std::lock_guard lock(s.mutex_);

        // 控制台输出：Warn 及以上走 stderr，便于管道分离正常输出与错误
        if (s.console_enabled_.load(std::memory_order_relaxed)) {
            std::FILE* console = level >= Level::Warn ? stderr : stdout;
            std::string line;
            if (isTty(console)) {
                line = std::format("{} {}[{}]\x1b[0m {} {}\n", timestamp, levelColor(level),
                                   level_text, location_text, message);
            } else {
                line = std::format("{} [{}] {} {}\n", timestamp, level_text, location_text, message);
            }
            std::fwrite(line.data(), 1, line.size(), console);
            std::fflush(console);
        }

        // 文件输出：纯文本（无颜色），每条落盘，崩溃时不丢日志
        if (s.file_ != nullptr) {
            const std::string line =
                std::format("{} [{}] {} {}\n", timestamp, level_text, location_text, message);
            std::fwrite(line.data(), 1, line.size(), s.file_);
            std::fflush(s.file_);
        }
    } catch (...) {
        // 日志系统自身故障（内存不足等）静默忽略，不影响调用方
    }
}

} // namespace detail

} // namespace ow::log
