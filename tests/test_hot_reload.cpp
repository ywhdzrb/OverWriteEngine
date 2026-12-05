// 热重载自检：mtime 触发、后台构建、主线程应用、失败回滚、多文件与生命周期。
// 运行方式：ctest --test-dir build -R test_hot_reload --output-on-failure

#include <ow/asset/hot_reloader.hpp>
#include <ow/task.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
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

const std::string kDir = "/tmp/opencode/hot_reload_test";

std::string filePath(const std::string& name) {
    return kDir + "/" + name;
}

void writeFile(const std::string& path, const std::string& content) {
    std::ofstream out(path);
    out << content;
}

// 写入并确保 mtime 前进（tmpfs 精度 ns，但保险起见隔 20ms）
void touchFile(const std::string& path, const std::string& content) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    writeFile(path, content);
}

} // namespace

int main() {
    std::error_code error;
    std::filesystem::create_directories(kDir, error);

    // 1. 初始不触发；修改后触发后台构建与主线程应用
    {
        const std::string path = filePath("asset_a.txt");
        writeFile(path, "v1");
        ow::TaskScheduler tasks(2);
        ow::asset::HotReloader reloader(tasks);
        std::string current = "v1";
        std::atomic<int> applies{0};
        reloader.watch(
            path,
            [path]() -> std::shared_ptr<void> {
                std::ifstream in(path);
                std::string content;
                in >> content;
                return std::make_shared<std::string>(content);
            },
            [&current, &applies](std::shared_ptr<void> result) {
                current = *std::static_pointer_cast<std::string>(result);
                applies.fetch_add(1);
                return true;
            });
        check(reloader.watchCount() == 1, "监听注册");
        reloader.poll();
        reloader.waitAll();
        check(applies.load() == 0, "初始不触发");

        touchFile(path, "v2");
        reloader.poll();
        reloader.waitAll();
        check(applies.load() == 1, "文件修改触发一次");
        check(current == "v2", "应用替换资产");
    }

    // 2. 构建失败（返回空）自动回滚：apply 不执行、旧值保留
    {
        const std::string path = filePath("asset_b.txt");
        writeFile(path, "old");
        ow::TaskScheduler tasks(2);
        ow::asset::HotReloader reloader(tasks);
        std::string current = "old";
        std::atomic<int> applies{0};
        reloader.watch(
            path, []() -> std::shared_ptr<void> { return nullptr; },
            [&current, &applies](std::shared_ptr<void>) {
                current = "new";
                applies.fetch_add(1);
                return true;
            });
        touchFile(path, "broken");
        reloader.poll();
        reloader.waitAll();
        check(applies.load() == 0, "构建返回空不应用");
        check(current == "old", "构建失败保留旧资产");
    }

    // 3. 构建抛异常：不崩溃、不应用
    {
        const std::string path = filePath("asset_c.txt");
        writeFile(path, "old");
        ow::TaskScheduler tasks(2);
        ow::asset::HotReloader reloader(tasks);
        std::string current = "old";
        reloader.watch(
            path, []() -> std::shared_ptr<void> { throw std::runtime_error("解析失败"); },
            [&current](std::shared_ptr<void>) {
                current = "new";
                return true;
            });
        touchFile(path, "bad");
        reloader.poll();
        reloader.waitAll();
        check(current == "old", "构建异常保留旧资产");
    }

    // 4. 应用拒绝（返回 false）：旧值保留
    {
        const std::string path = filePath("asset_d.txt");
        writeFile(path, "old");
        ow::TaskScheduler tasks(2);
        ow::asset::HotReloader reloader(tasks);
        std::string current = "old";
        reloader.watch(
            path,
            []() -> std::shared_ptr<void> { return std::make_shared<int>(1); },
            [&current](std::shared_ptr<void>) {
                // 拒绝替换：不修改状态，返回 false 由热重载器记录并保留旧资产
                return false;
            });
        touchFile(path, "reject");
        reloader.poll();
        reloader.waitAll();
        check(current == "old", "应用拒绝保留旧资产");
    }

    // 5. 多文件独立监听
    {
        const std::string path_a = filePath("multi_a.txt");
        const std::string path_b = filePath("multi_b.txt");
        writeFile(path_a, "a1");
        writeFile(path_b, "b1");
        ow::TaskScheduler tasks(3);
        ow::asset::HotReloader reloader(tasks);
        std::string value_a = "a1";
        std::string value_b = "b1";
        const auto make_build = [](const std::string& path) {
            return [path]() -> std::shared_ptr<void> {
                std::ifstream in(path);
                std::string content;
                in >> content;
                return std::make_shared<std::string>(content);
            };
        };
        reloader.watch(path_a, make_build(path_a),
                       [&value_a](std::shared_ptr<void> result) {
                           value_a = *std::static_pointer_cast<std::string>(result);
                           return true;
                       });
        reloader.watch(path_b, make_build(path_b),
                       [&value_b](std::shared_ptr<void> result) {
                           value_b = *std::static_pointer_cast<std::string>(result);
                           return true;
                       });
        touchFile(path_a, "a2");
        reloader.poll();
        reloader.waitAll();
        check(value_a == "a2" && value_b == "b1", "改动 A 不影响 B");
        touchFile(path_b, "b2");
        reloader.poll();
        reloader.waitAll();
        check(value_a == "a2" && value_b == "b2", "改动 B 生效");
    }

    // 6. 文件缺失不崩溃
    {
        const std::string path = filePath("missing.txt");
        std::filesystem::remove(path, error);
        ow::TaskScheduler tasks(2);
        ow::asset::HotReloader reloader(tasks);
        std::atomic<int> applies{0};
        reloader.watch(
            path,
            []() -> std::shared_ptr<void> { return std::make_shared<int>(0); },
            [&applies](std::shared_ptr<void>) {
                applies.fetch_add(1);
                return true;
            });
        reloader.poll();
        reloader.waitAll();
        check(applies.load() == 0, "缺失文件不触发");
    }

    // 7. 构建期间不重复触发：慢构建 + 连续 poll
    {
        const std::string path = filePath("slow.txt");
        writeFile(path, "v1");
        ow::TaskScheduler tasks(2);
        ow::asset::HotReloader reloader(tasks);
        std::atomic<int> builds{0};
        std::atomic<int> applies{0};
        reloader.watch(
            path,
            [&builds, path]() -> std::shared_ptr<void> {
                builds.fetch_add(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
                std::ifstream in(path);
                std::string content;
                in >> content;
                return std::make_shared<std::string>(content);
            },
            [&applies](std::shared_ptr<void>) {
                applies.fetch_add(1);
                return true;
            });
        touchFile(path, "v2");
        reloader.poll();
        // 构建在途：再次 poll 不应重复提交
        reloader.poll();
        reloader.waitAll();
        check(builds.load() == 1, "构建期间不重复触发");
        check(applies.load() == 1, "慢构建最终只应用一次");
    }

    // 8. 写入后未 waitAll 时 pendingCount > 0（慢构建）
    {
        const std::string path = filePath("pending.txt");
        writeFile(path, "v1");
        ow::TaskScheduler tasks(2);
        ow::asset::HotReloader reloader(tasks);
        reloader.watch(
            path,
            []() -> std::shared_ptr<void> {
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
                return std::make_shared<int>(1);
            },
            [](std::shared_ptr<void>) { return true; });
        touchFile(path, "v2");
        reloader.poll();
        check(reloader.pendingCount() >= 1, "构建在途计数");
        reloader.waitAll();
        check(reloader.pendingCount() == 0, "完成后计数归零");
    }

    std::filesystem::remove_all(kDir, error);

    if (g_failures == 0) {
        std::printf("[OK] hot_reload 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
