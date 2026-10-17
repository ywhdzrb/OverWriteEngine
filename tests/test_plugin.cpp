// 插件系统自检：注册表（名称序/重名拒绝）、生命周期编排、onStart 异常语义。
// 运行方式：ctest --test-dir build --output-on-failure

#include "test_plugin_globals.hpp"

#include <ow/plugin/plugin.hpp>

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace test_plugin {
std::vector<std::string> g_events;
bool g_dup_a_started = false;
bool g_dup_b_started = false;
bool g_boom_stopped = false;
} // namespace test_plugin

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

// 正常模块：记录事件（验证名称序启动与逆序停止）
struct AlphaModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context&) override {
        test_plugin::g_events.emplace_back("alpha.start");
    }

    void onStop(const ow::plugin::Context&) override {
        test_plugin::g_events.emplace_back("alpha.stop");
    }
};

struct BetaModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context&) override {
        test_plugin::g_events.emplace_back("beta.start");
    }

    void onStop(const ow::plugin::Context&) override {
        test_plugin::g_events.emplace_back("beta.stop");
    }
};

// onStart 抛异常：验证其后不会收到 onStop
struct BoomModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context&) override {
        throw std::runtime_error("onStart 故意失败");
    }

    void onStop(const ow::plugin::Context&) override {
        test_plugin::g_boom_stopped = true;
    }
};

} // namespace

OW_PLUGIN(alpha, AlphaModule);
OW_PLUGIN(beta, BetaModule);
OW_PLUGIN(boom, BoomModule);

int main() {
    // 1. 注册表：非空、字典序、重名只保留一个
    {
        const std::vector<const char*> names = ow::plugin::Registry::registeredNames();
        check(!names.empty(), "注册表非空");

        bool sorted = true;
        int dup_count = 0;
        for (std::size_t i = 0; i < names.size(); ++i) {
            const std::string_view name(names[i]);
            if (name == "dup") {
                ++dup_count;
            }
            if (i > 0 && std::string_view(names[i - 1]) > name) {
                sorted = false;
            }
        }
        check(sorted, "registeredNames 按字典序");
        check(dup_count == 1, "重名插件只保留一个注册项");
    }

    // 1.5 start 之前的 update 为 no-op
    {
        ow::plugin::Context context;
        ow::plugin::PluginHost host(context);
        host.update(0.016f);
        check(test_plugin::g_events.empty(), "start 之前的 update 不产生任何回调");
    }

    // 2. 生命周期：名称序启动、逆序停止、重名恰好一个、onStart 失败不触发 onStop、
    //    start/stop 幂等、stop 后可重启
    {
        ow::plugin::Context context;  // 测试环境：服务指针全部为空
        ow::plugin::PluginHost host(context);

        host.start();
        host.start();  // 幂等：不应重复 onStart

        check(test_plugin::g_events.size() >= 2 && test_plugin::g_events[0] == "alpha.start" &&
                  test_plugin::g_events[1] == "beta.start",
              "启动顺序为名称字典序（alpha 先于 beta）");
        check(test_plugin::g_dup_a_started != test_plugin::g_dup_b_started,
              "重名插件恰好一个被实例化");
        check(!test_plugin::g_boom_stopped, "onStart 失败的模块不接收 onStop");

        host.update(0.016f);

        const std::size_t before_stop = test_plugin::g_events.size();
        host.stop();
        const std::size_t after_stop = test_plugin::g_events.size();
        check(after_stop == before_stop + 2, "停止时两个记录事件的模块各收到一次 onStop");
        check(test_plugin::g_events[after_stop - 2] == "beta.stop" &&
                  test_plugin::g_events[after_stop - 1] == "alpha.stop",
              "停止顺序与启动相反");

        host.stop();  // 幂等
        check(test_plugin::g_events.size() == after_stop, "重复 stop 无副作用");
        check(!test_plugin::g_boom_stopped, "全程未失败的模块之外不产生 onStop");

        // stop 后允许再次 start：重新实例化全部插件
        const std::size_t before_restart = test_plugin::g_events.size();
        host.start();
        check(test_plugin::g_events.size() == before_restart + 2,
              "stop 后可重新 start（重新实例化全部插件）");
        host.stop();
    }

    if (g_failures == 0) {
        std::fprintf(stderr, "[OK] 插件系统自检全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项检查失败\n", g_failures);
    return 1;
}
