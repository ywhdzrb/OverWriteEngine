// MMD 导入插件注册：解析器为纯 CPU 数据接口，Module 只做启动日志。

#include "mmd.hpp"

#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>

namespace {

struct MmdModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[mmd] PMX/VMD 导入就绪（30fps 线性采样，左手系镜像）");
    }
};

} // namespace

OW_PLUGIN(mmd, MmdModule);
