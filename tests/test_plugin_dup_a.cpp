// 重名测试 fixture A：与 dup_b 注册同名插件（"dup"），验证恰好一个被接受。
// 是否被接受取决于静态初始化顺序，测试只断言"恰好一个"。

#include "test_plugin_globals.hpp"

#include <ow/plugin/plugin.hpp>

namespace {

struct DupModuleA final : ow::plugin::Module {
    void onStart(const ow::plugin::Context&) override {
        test_plugin::g_dup_a_started = true;
    }
};

} // namespace

OW_PLUGIN(dup, DupModuleA);
