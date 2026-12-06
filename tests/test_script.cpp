// 脚本系统自检：Lua 执行、错误隔离、场景绑定、onUpdate 驱动。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/script/script_engine.hpp>

#include <sol/sol.hpp>

#include <ow/scene/scene.hpp>

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool approx(double a, double b) {
    return a > b - 1e-6 && a < b + 1e-6;
}

} // namespace

int main() {
    // 1. 基本执行与全局变量
    {
        ow::script::ScriptEngine engine;
        check(engine.runString("answer = 6 * 7", "test"), "简单脚本执行成功");
        double answer = 0.0;
        check(engine.getNumber("answer", answer) && approx(answer, 42.0),
              "脚本全局变量可读回");
        engine.setNumber("injected", 3.5);
        check(engine.runString("injected = injected * 2", "test"), "注入变量可被脚本读取");
        check(engine.getNumber("injected", answer) && approx(answer, 7.0),
              "注入变量修改后回传");
    }

    // 2. 语法错误与运行时错误都被捕获
    {
        ow::script::ScriptEngine engine;
        check(!engine.runString("this is not lua", "bad_syntax"), "语法错误返回 false");
        check(engine.errorCount() == 1, "语法错误计数");
        check(!engine.lastError().empty(), "记录错误信息");
        check(!engine.runString("error('boom')", "bad_runtime"), "运行时错误返回 false");
        check(engine.errorCount() == 2, "运行时错误计数");
    }

    // 3. 场景绑定：创建实体、写 Transform
    {
        ow::scene::Scene scene;
        ow::script::ScriptEngine engine;
        engine.bindScene(scene);
        check(engine.runString(R"(
            h = ow.scene.create()
            ow.scene.set_position(h, 1.0, 2.0, 3.0)
            ow.scene.set_scale(h, 2.0, 2.0, 2.0)
            ow.scene.set_euler(h, 0.0, 90.0, 0.0)
            count = ow.scene.count()
        )",
                               "scene_bind"),
              "场景绑定脚本执行成功");
        double count = 0.0;
        check(engine.getNumber("count", count) && approx(count, 1.0), "脚本创建实体");
        check(scene.entityCount() == 1, "场景实体数与脚本一致");
        scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
            check(approx(entity.transform().position_.x, 1.0) &&
                      approx(entity.transform().position_.y, 2.0) &&
                      approx(entity.transform().position_.z, 3.0),
                  "脚本写入位置");
            check(approx(entity.transform().scale_.x, 2.0), "脚本写入缩放");
        });
    }

    // 4. onUpdate 驱动与累计时间
    {
        ow::scene::Scene scene;
        ow::script::ScriptEngine engine;
        engine.bindScene(scene);
        check(engine.runString(R"(
            total = 0.0
            ticks = 0
            ow.onUpdate(function(dt)
                total = total + dt
                ticks = ticks + 1
            end)
        )",
                               "update_bind"),
              "注册 onUpdate 成功");
        check(engine.updateCallbackCount() == 1, "回调数量为 1");
        engine.update(0.25f);
        engine.update(0.25f);
        double total = 0.0;
        double ticks = 0.0;
        check(engine.getNumber("total", total) && approx(total, 0.5), "dt 累计正确");
        check(engine.getNumber("ticks", ticks) && approx(ticks, 2.0), "回调每帧调用");
    }

    // 5. 回调抛错：记录并移除，不影响后续帧
    {
        ow::script::ScriptEngine engine;
        check(engine.runString(R"(
            ow.onUpdate(function(dt) error('callback failed') end)
        )",
                               "update_error"),
              "注册失败回调成功");
        engine.update(0.016f);
        check(engine.errorCount() == 1, "回调错误被记录");
        check(engine.updateCallbackCount() == 0, "失败回调被移除");
        engine.update(0.016f);
        check(engine.errorCount() == 1, "移除后不再刷错误");
    }

    // 6. 脚本内日志不中断执行
    {
        ow::script::ScriptEngine engine;
        check(engine.runString(R"(
            ow.log.info("hello from lua")
            ow.log.warn("warn from lua")
            after_log = 1
        )",
                               "logging"),
              "日志绑定可用");
        double after = 0.0;
        check(engine.getNumber("after_log", after) && approx(after, 1.0), "日志后继续执行");
    }

    // 7. 沙箱：危险库禁用 + 指令预算中止死循环
    {
        ow::script::ScriptEngine engine;
        engine.setInstructionBudget(200000);
        check(engine.runString(R"(
            unsafe = (io ~= nil) or (os ~= nil) or (dofile ~= nil) or (loadfile ~= nil)
                or (coroutine ~= nil) or (require ~= nil) or (package ~= nil)
                or (debug ~= nil) or (load ~= nil) or (collectgarbage ~= nil)
                or (print ~= nil) or (warn ~= nil) or (string.dump ~= nil)
            safe = unsafe and 0 or 1
        )",
                               "sandbox_libs"),
              "沙箱库检查脚本执行");
        double safe = 0.0;
        check(engine.getNumber("safe", safe) && approx(safe, 1.0),
              "io/os/dofile/loadfile/coroutine/require/package/debug/load/gc/print 已禁用");

        check(!engine.runString("while true do end", "infinite_loop"),
              "死循环被指令预算中止");
        const std::size_t after_bare_loop = engine.errorCount();
        check(engine.lastError().find("预算") != std::string::npos,
              "错误信息包含指令预算");
        check(engine.runString("recovered = 1", "recover"), "中止后 Lua 状态仍可用");
        double recovered = 0.0;
        check(engine.getNumber("recovered", recovered) && approx(recovered, 1.0),
              "中止后脚本可继续执行");

        // pcall 捕获预算错误也不能骗过宿主：粘滞标志仍判失败
        check(!engine.runString(R"(
            caught = pcall(function() while true do end end)
            after_catch = 1
        )",
                                "pcall_budget"),
              "pcall 捕获预算仍返回失败");
        check(engine.errorCount() == after_bare_loop + 1, "pcall 预算被记录");
        // 外层循环里反复 pcall：预算错误在 hook count=1 下继续抛出，不会挂死
        check(!engine.runString(
                  "while true do pcall(function() while true do end end) end",
                  "pcall_loop"),
              "pcall 外层循环被中止");
        const std::size_t after_pcall_loop = engine.errorCount();

        // __gc 终结器被禁用（Lua 在 GC 元方法里关闭 hook，不能放行）
        check(!engine.runString(
                  "local mt = {__gc = function() while true do end end}; setmetatable({}, mt)",
                  "gc_finalizer"),
              "__gc 注册被拒绝");
        check(engine.errorCount() == after_pcall_loop + 1, "__gc 拒绝被记录");
        check(engine.runString(
                  "local t = setmetatable({}, {__index = function() return 7 end}); normal_mt = t.x",
                  "normal_mt"),
              "普通 setmetatable 仍可用");
        double normal_mt = 0.0;
        check(engine.getNumber("normal_mt", normal_mt) && approx(normal_mt, 7.0),
              "普通元表行为");

        // __index 副作用注入 __gc、__metatable 保护、setmetatable(t,nil)、rawset 事后添加
        check(engine.runString(R"(
            local mt = setmetatable({}, {__index = function(t, key)
                if key == "__gc" then
                    rawset(t, "__gc", function() gc_injected = 1 end)
                    return nil
                end
                return nil
            end})
            local injected = setmetatable({}, mt)

            local protected = setmetatable({}, {__metatable = "locked"})
            local protected_ok = pcall(setmetatable, protected, {})
            protected_rejected = protected_ok and 0 or 1

            local removable = setmetatable({}, {__index = function() return 5 end})
            local had_mt = getmetatable(removable) ~= nil
            setmetatable(removable, nil)
            removed_ok = (had_mt and getmetatable(removable) == nil) and 1 or 0

            local raw_mt = {}
            local raw_target = setmetatable({}, raw_mt)
            rawset(raw_mt, "__gc", function() gc_rawset = 1 end)
        )",
                                "mt_semantics"),
              "__index 注入/受保护元表/nil 元表脚本执行");
        engine.state().collect_garbage();
        double injected = 0.0;
        double rawset = 0.0;
        double removed_ok = 0.0;
        double protected_rejected = 0.0;
        const bool has_injected = engine.getNumber("gc_injected", injected);
        const bool has_rawset = engine.getNumber("gc_rawset", rawset);
        check(!has_injected && !has_rawset,
              "setmetatable __index 注入/事后 rawset 不注册 __gc");
        check(engine.getNumber("removed_ok", removed_ok) && approx(removed_ok, 1.0),
              "setmetatable(t, nil) 移除元表");
        check(engine.getNumber("protected_rejected", protected_rejected) &&
                  approx(protected_rejected, 1.0),
              "__metatable 保护生效");

        check(engine.runString(
                  "ow.onUpdate(function(dt) while true do end end)", "bad_update"),
              "死循环回调注册");
        engine.update(0.016f);
        const std::size_t after_callback_loop = engine.errorCount();
        check(after_callback_loop > after_pcall_loop, "回调死循环被记录");
        check(engine.updateCallbackCount() == 0, "死循环回调被移除");

        check(engine.runString(
                  "ow.onUpdate(function(dt) pcall(function() while true do end end) end)",
                  "pcall_update"),
              "pcall 回调注册");
        engine.update(0.016f);
        check(engine.errorCount() > after_callback_loop, "pcall 回调预算被记录");
        check(engine.updateCallbackCount() == 0, "pcall 回调被移除");
    }

    if (g_failures == 0) {
        std::printf("[OK] 脚本系统全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
