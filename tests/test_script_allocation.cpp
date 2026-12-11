// 脚本单次分配预算测试：默认 64MiB 上限拒绝大分配，失败后引擎仍可执行，
// 调整/关闭上限后行为恢复。

#include <ow/script/script_engine.hpp>

#include <cstdio>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

} // namespace

int main() {
    using namespace ow;

    script::ScriptEngine engine;
    check(engine.maxAllocationSize() == 64U << 20U, "默认单次分配上限 64MiB");

    check(!engine.runString("big = string.rep('x', 128 * 1024 * 1024)"),
          "超过单次上限的分配失败");
    check(engine.memoryBudgetExceeded(), "失败被标记为内存错误");
    check(engine.lastError().find("内存") != std::string::npos ||
              engine.lastError().find("memory") != std::string::npos,
          "错误信息包含内存错误");

    check(engine.runString("small = 1 + 1"), "失败后引擎仍可执行脚本");
    double value = 0.0;
    check(engine.getNumber("small", value) && value == 2.0, "后续脚本结果正确");
    check(!engine.memoryBudgetExceeded(), "下次执行前复位失败标记");

    engine.setMaxAllocationSize(1U << 20U);
    check(engine.maxAllocationSize() == (1U << 20U), "可调低单次上限");
    check(!engine.runString("mid = string.rep('y', 2 * 1024 * 1024)"),
          "调低上限后 2MiB 分配失败");
    check(engine.runString("ok = 4"), "调低上限后小脚本仍可执行");

    engine.setMaxAllocationSize(0);
    check(engine.runString("large = string.rep('z', 2 * 1024 * 1024)"),
          "关闭上限后允许大分配");

    if (g_failures == 0) {
        std::printf("[OK] 脚本单次分配预算全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
