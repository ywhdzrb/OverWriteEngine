// 脚本系统自检：Lua 执行、错误隔离、场景绑定、onUpdate 驱动。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/script/script_engine.hpp>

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

    if (g_failures == 0) {
        std::printf("[OK] 脚本系统全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
