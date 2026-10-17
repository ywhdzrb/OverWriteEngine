// 示例插件：演示最小接入（注册宏 + 生命周期钩子 + Context 服务访问）。
// 接入方式：CMake 里 target_link_libraries(你的目标 PRIVATE ow_plugin_hello)。

#include <cstddef>

#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>

namespace {

struct HelloModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        const std::size_t entities = context.scene != nullptr ? context.scene->entityCount() : 0;
        OW_LOG_INFO("[hello] 插件启动（场景实体数：{}）", entities);
    }

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        (void)context;
        elapsed_seconds_ += delta_seconds;
    }

    void onStop(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[hello] 插件关闭（累计运行 {:.2f} 秒）", elapsed_seconds_);
    }

private:
    float elapsed_seconds_ = 0.0f;
};

} // namespace

OW_PLUGIN(hello, HelloModule);
