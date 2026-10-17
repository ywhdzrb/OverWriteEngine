// OverWriteEngine 日志系统。
// 职责：分级日志、控制台输出（Warn 及以上走 stderr，终端下彩色）与可选文件输出，线程安全。
// 依赖：仅标准库（<format> / <source_location>）。
// 用法：
//   ow::log::setLevel(ow::log::Level::Debug);
//   ow::log::setLogFile("run.log");
//   OW_LOG_INFO("窗口尺寸 {}x{}", width, height);
// 约定：OW_LOG_* 宏在调用点捕获文件与行号；格式串经 std::format_string 编译期检查。

#pragma once

#include <format>
#include <source_location>
#include <string_view>
#include <utility>

namespace ow::log {

// 日志级别，数值越大越严重。过滤阈值为"最低输出级别"（默认 Info）。
enum class Level {
    Trace,  // 最细粒度，仅开发排查用
    Debug,  // 开发期调试信息
    Info,   // 常规运行信息
    Warn,   // 可恢复的异常情况
    Error,  // 功能失败，程序可继续运行
    Fatal,  // 严重错误（本系统只负责记录，退出策略由上层决定）
};

// 返回级别的大写名称（"TRACE" ... "FATAL"）
std::string_view levelName(Level level) noexcept;

// 设置过滤阈值：低于该级别的日志被丢弃。默认 Level::Info。
// 线程安全，可在运行期任意时刻调用。
void setLevel(Level level) noexcept;

// 控制台输出开关（默认开启）。关闭后日志仅写入文件。
void setConsoleEnabled(bool enabled) noexcept;

// 设置/切换日志文件（追加模式）。返回是否成功。
// 重复调用会关闭旧文件并打开新文件；打开失败时不改变现有输出状态。
// 日志此后同时输出到控制台（若已开启）与该文件。
[[nodiscard]] bool setLogFile(std::string_view path);

namespace detail {

// 当前过滤阈值。供头文件内模板做早期过滤，避免无谓的格式化开销。
Level threshold() noexcept;

// 输出一条已格式化的日志：时间戳 + 级别 + 位置 + 消息。线程安全。
// 内部承诺不抛异常：日志系统自身故障不得拖垮调用方。
void logLine(Level level, std::string_view message, const std::source_location& location) noexcept;

} // namespace detail

// 格式化并输出一条日志。一般通过 OW_LOG_* 宏调用（宏负责捕获调用位置）。
// 消息先过滤后格式化：低于阈值的日志零格式化开销。
template <typename... Args>
void write(Level level, const std::source_location& location,
           std::format_string<Args...> format, Args&&... args) {
    if (level < detail::threshold()) {
        return;
    }
    detail::logLine(level, std::format(format, std::forward<Args>(args)...), location);
}

} // namespace ow::log

// 分级日志宏。注意：实参中含顶层逗号的表达式（如 std::pair{1, 2}）会被宏拆参，
// 需自行加一层括号：（std::pair{1, 2}）
#define OW_LOG_TRACE(...) \
    ::ow::log::write(::ow::log::Level::Trace, ::std::source_location::current(), __VA_ARGS__)
#define OW_LOG_DEBUG(...) \
    ::ow::log::write(::ow::log::Level::Debug, ::std::source_location::current(), __VA_ARGS__)
#define OW_LOG_INFO(...) \
    ::ow::log::write(::ow::log::Level::Info, ::std::source_location::current(), __VA_ARGS__)
#define OW_LOG_WARN(...) \
    ::ow::log::write(::ow::log::Level::Warn, ::std::source_location::current(), __VA_ARGS__)
#define OW_LOG_ERROR(...) \
    ::ow::log::write(::ow::log::Level::Error, ::std::source_location::current(), __VA_ARGS__)
#define OW_LOG_FATAL(...) \
    ::ow::log::write(::ow::log::Level::Fatal, ::std::source_location::current(), __VA_ARGS__)
