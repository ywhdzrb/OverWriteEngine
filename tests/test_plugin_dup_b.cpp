// 重名测试 fixture B：与 dup_a 注册同名插件（"dup"），验证恰好一个被接受。

#include "test_plugin_globals.hpp"

#include <ow/plugin/plugin.hpp>

namespace {

struct DupModuleB final : ow::plugin::Module {
    void onStart(const ow::plugin::Context&) override {
        test_plugin::g_dup_b_started = true;
    }
};

} // namespace

OW_PLUGIN(dup, DupModuleB);
