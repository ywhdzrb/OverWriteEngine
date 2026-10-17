// 插件系统测试的跨 TU 共享状态。
// test_plugin.cpp 定义这些变量；dup / boom 的 fixture TU 使用它们。

#pragma once

#include <string>
#include <vector>

namespace test_plugin {

// 生命周期事件记录（按发生顺序）
extern std::vector<std::string> g_events;

// 重名插件（dup）的两个候选模块：恰好一个会被实例化
extern bool g_dup_a_started;
extern bool g_dup_b_started;

// onStart 抛异常的模块：验证其 onStop 不被调用
extern bool g_boom_stopped;

} // namespace test_plugin
