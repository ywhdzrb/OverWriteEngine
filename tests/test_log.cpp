// 日志系统自检：文件输出格式、级别过滤、非法路径处理、多线程并发写入。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/log.hpp>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

// 读取整个文件内容（文件不存在时返回空串）
std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

// 统计子串出现次数
std::size_t countOccurrences(const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    for (std::size_t pos = text.find(needle); pos != std::string::npos;
         pos = text.find(needle, pos + 1)) {
        ++count;
    }
    return count;
}

} // namespace

int main() {
    const std::string log_path = "/tmp/ow_test_log.txt";
    std::remove(log_path.c_str());

    // 1. 基本输出：级别标签、参数替换、位置信息；文件内容不含 ANSI 转义
    check(ow::log::setLogFile(log_path), "setLogFile 对可写路径应返回 true");
    ow::log::setLevel(ow::log::Level::Trace);
    OW_LOG_INFO("hello {}", "world");
    OW_LOG_WARN("count={}", 42);

    std::string content = readFile(log_path);
    check(content.find("[INFO]") != std::string::npos, "应包含 [INFO] 级别标签");
    check(content.find("hello world") != std::string::npos, "格式化参数应正确替换");
    check(content.find("[WARN]") != std::string::npos && content.find("] count=42") != std::string::npos,
          "WARN 行内容应正确");
    check(content.find("test_log.cpp:") != std::string::npos, "应包含调用点文件名与行号");
    check(content.find("\x1b[") == std::string::npos, "文件输出不应含 ANSI 转义码");

    // 2. 非法路径：返回 false，且不破坏现有输出
    check(!ow::log::setLogFile(""), "空路径应返回 false");
    OW_LOG_ERROR("still_writes_to_old_file");
    content = readFile(log_path);
    check(content.find("still_writes_to_old_file") != std::string::npos,
          "打开新文件失败后应继续写旧文件");

    // 3. 级别过滤：低于阈值的日志被丢弃
    ow::log::setLevel(ow::log::Level::Warn);
    OW_LOG_DEBUG("filtered_out");
    OW_LOG_INFO("filtered_out");
    OW_LOG_ERROR("passed_filter");
    content = readFile(log_path);
    check(content.find("filtered_out") == std::string::npos, "低于阈值的日志应被丢弃");
    check(content.find("passed_filter") != std::string::npos, "不低于阈值的日志应输出");

    // 4. 并发写入：8 线程 x 500 条，落盘条数应精确一致
    ow::log::setConsoleEnabled(false);  // 批量写入只落文件，避免测试刷屏
    constexpr int thread_count = 8;
    constexpr int per_thread = 500;
    const std::size_t before = countOccurrences(readFile(log_path), "concurrent");
    {
        std::vector<std::thread> threads;
        threads.reserve(thread_count);
        for (int i = 0; i < thread_count; ++i) {
            threads.emplace_back([i] {
                for (int j = 0; j < per_thread; ++j) {
                    OW_LOG_ERROR("concurrent t{} n{}", i, j);
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
    }
    const std::size_t after = countOccurrences(readFile(log_path), "concurrent");
    check(after - before == static_cast<std::size_t>(thread_count * per_thread),
          "并发写入条数应与发送条数一致");

    if (g_failures == 0) {
        std::fprintf(stderr, "[OK] 日志系统自检全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项检查失败\n", g_failures);
    return 1;
}
