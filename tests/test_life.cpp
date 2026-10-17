// 生命周期与所有权系统自检：Pool 的句柄/回收/钩子/异常安全，SystemManager 的顺序/回滚/异常。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/life.hpp>

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

// 跨用例的事件序列（钩子调用顺序的记录器）
std::vector<std::string> g_events;

void resetEvents() {
    g_events.clear();
}

// 带钩子的对象：记录 onStart / onStop
struct HookedObj {
    int value_ = 0;

    explicit HookedObj(int value) : value_(value) {}

    void onStart() { g_events.emplace_back("obj.start"); }
    void onStop() { g_events.emplace_back("obj.stop"); }
};

// 无钩子对象：验证零侵入接入
struct PlainObj {
    int value_ = 0;

    explicit PlainObj(int value) : value_(value) {}
};

// onStart 抛异常：验证创建回滚
struct ThrowingStartObj {
    void onStart() { throw std::runtime_error("onStart 失败"); }
};

// onStop 抛异常：验证回收不中断
struct ThrowingStopObj {
    void onStop() { throw std::runtime_error("onStop 失败"); }
};

// 系统类型（零侵入，仅实现钩子成员）
struct SystemA {
    int tag_ = 1;

    void onStart() { g_events.emplace_back("A.start"); }
    void onStop() { g_events.emplace_back("A.stop"); }
};

struct SystemB {
    void onStart() { g_events.emplace_back("B.start"); }
    void onStop() { g_events.emplace_back("B.stop"); }
};

struct SystemC {
    void onStart() { g_events.emplace_back("C.start"); }
    void onStop() { g_events.emplace_back("C.stop"); }
};

// 无钩子系统：注册启动后正常工作，生命周期调用为空操作
struct PlainSystem {
    int value_ = 5;
};

// 启动失败的系统
struct FailingStart {
    void onStart() { throw std::runtime_error("启动失败"); }
};

// 关闭失败的系统（记录事件后抛出）
struct FailingStop {
    void onStart() {}

    void onStop() {
        g_events.emplace_back("FS.stop");
        throw std::runtime_error("关闭失败");
    }
};

// 构造注入目标：验证"后注册系统接收先注册系统的引用"
struct Dependent {
    SystemA* dep_ = nullptr;

    explicit Dependent(SystemA& dependency) : dep_(&dependency) {}
};

// 概念检测机制本身的编译期验证
static_assert(ow::life::HasOnStart<HookedObj>);
static_assert(!ow::life::HasOnStart<PlainObj>);
static_assert(ow::life::HasOnStop<HookedObj>);
static_assert(!ow::life::HasOnStop<PlainObj>);

void testPoolBasics() {
    ow::life::Pool<PlainObj> pool;
    check(pool.aliveCount() == 0, "初始池应为空");

    auto h1 = pool.create(11);
    auto h2 = pool.create(22);
    check(pool.aliveCount() == 2, "创建后存活计数正确");
    check(pool.get(h1) != nullptr && pool.get(h1)->value_ == 11, "句柄可取到对象");
    check(pool.get(h2) != nullptr && pool.get(h2)->value_ == 22, "第二个对象值正确");

    pool.destroy(h1);
    check(pool.get(h1) == nullptr, "destroy 后句柄立即失效");
    check(pool.aliveCount() == 1, "destroy 后存活计数减一");
    check(pool.get(h2) != nullptr && pool.get(h2)->value_ == 22, "其余对象不受影响");

    pool.destroy(h1);
    check(pool.aliveCount() == 1, "重复 destroy 为空操作");

    check(pool.get({}) == nullptr, "空句柄永远无效");
    check(pool.get({999, 0}) == nullptr, "越界句柄返回 nullptr");
}

void testPoolRecycle() {
    ow::life::Pool<PlainObj> pool;
    auto h1 = pool.create(1);
    pool.destroy(h1);
    pool.collect();
    check(pool.aliveCount() == 0, "collect 后对象已回收");

    auto h2 = pool.create(2);
    check(h2.index == h1.index, "回收的槽位应被复用");
    check(pool.get(h1) == nullptr, "槽位复用后旧句柄依然失效（代数已变）");
    check(pool.get(h2) != nullptr && pool.get(h2)->value_ == 2, "新句柄有效");
}

void testPoolHooks() {
    resetEvents();
    ow::life::Pool<HookedObj> pool;
    auto h = pool.create(7);
    check(g_events.size() == 1 && g_events[0] == "obj.start", "create 触发 onStart");

    pool.destroy(h);
    check(g_events.size() == 1, "destroy 阶段不触发钩子（延迟回收）");
    check(pool.get(h) == nullptr, "destroy 后立即不可访问");

    pool.collect();
    check(g_events.size() == 2 && g_events[1] == "obj.stop", "collect 触发 onStop");
    check(pool.aliveCount() == 0, "collect 后对象回收完成");
}

void testPoolDestroyInForEach() {
    ow::life::Pool<PlainObj> pool;
    for (int i = 0; i < 5; ++i) {
        (void)pool.create(i);
    }

    int visited = 0;
    pool.forEach([&](ow::life::Handle<PlainObj> handle, PlainObj& obj) {
        ++visited;
        if (obj.value_ % 2 == 0) {
            pool.destroy(handle);  // 遍历中销毁：必须安全
        }
    });
    check(visited == 5, "遍历应访问全部存活对象");
    check(pool.aliveCount() == 2, "遍历中销毁立即生效");

    pool.collect();
    int remaining = 0;
    pool.forEach([&](ow::life::Handle<PlainObj>, PlainObj&) { ++remaining; });
    check(remaining == 2, "回收后仅剩未销毁对象");
}

void testPoolClear() {
    resetEvents();
    ow::life::Pool<HookedObj> pool;
    (void)pool.create(1);
    (void)pool.create(2);
    auto h = pool.create(3);
    pool.destroy(h);  // 制造一个既有 pending 再 clear：应一并回收
    pool.clear();
    check(pool.aliveCount() == 0, "clear 后无存活对象");
    check(g_events.size() == 6, "clear 应触发全部 3 次 start 与 3 次 stop");
}

void testPoolCreateRollback() {
    ow::life::Pool<ThrowingStartObj> pool;
    bool threw = false;
    try {
        (void)pool.create();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "onStart 异常应传播给调用方");
    check(pool.aliveCount() == 0, "onStart 异常后不留下对象");

    threw = false;
    try {
        (void)pool.create();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw && pool.aliveCount() == 0, "回滚后池状态可重复使用");
}

void testPoolStopThrowing() {
    ow::life::Pool<ThrowingStopObj> pool;
    auto h = pool.create();
    pool.destroy(h);
    bool threw = false;
    try {
        pool.collect();
    } catch (...) {
        threw = true;
    }
    check(!threw, "onStop 异常应被吞掉");
    check(pool.aliveCount() == 0, "onStop 失败不阻止回收");

    auto h2 = pool.create();
    check(pool.get(h2) != nullptr, "回收后槽位可复用");
}

void testPoolDestructor() {
    resetEvents();
    {
        ow::life::Pool<HookedObj> pool;
        (void)pool.create(1);
        (void)pool.create(2);
    }  // 析构：应自动 clear（触发 onStop）
    check(g_events.size() == 4, "池析构应自动回收存活对象（触发 onStop）");
}

void testSystemOrder() {
    resetEvents();
    ow::life::SystemManager manager;
    auto& a = manager.add<SystemA>();
    manager.add<SystemB>();
    manager.add<SystemC>();
    check(a.tag_ == 1, "系统成员可正常使用");

    check(!manager.started(), "初始未启动");
    manager.start();
    check(manager.started(), "start 后状态为已启动");
    check(g_events == std::vector<std::string>({"A.start", "B.start", "C.start"}),
          "启动顺序应等于注册顺序");

    manager.stop();
    check(!manager.started(), "stop 后状态复位");
    check(g_events == std::vector<std::string>({"A.start", "B.start", "C.start",
                                                "C.stop", "B.stop", "A.stop"}),
          "关闭顺序应与启动相反");
}

void testSystemAccessAndInjection() {
    ow::life::SystemManager manager;
    auto& a = manager.add<SystemA>();
    check(manager.find<SystemA>() == &a, "find 返回已注册系统地址");
    check(manager.find<SystemB>() == nullptr, "未注册系统的 find 返回 nullptr");
    check(&manager.get<SystemA>() == &a, "get 返回系统引用");

    // 构造注入：后注册的系统接收先注册系统的引用
    auto& dependent = manager.add<Dependent>(manager.get<SystemA>());
    check(dependent.dep_ == &a, "构造期依赖注入生效");

    const ow::life::SystemManager& const_manager = manager;
    check(const_manager.find<SystemA>() == &a, "const find 可用");
}

void testSystemDuplicate() {
#ifdef NDEBUG
    // Release 构建：重复注册走异常路径，可测试
    ow::life::SystemManager manager;
    manager.add<SystemA>();
    bool threw = false;
    try {
        manager.add<SystemA>();
    } catch (const std::logic_error&) {
        threw = true;
    }
    check(threw, "重复注册应抛 logic_error");
#endif
    // Debug 构建：重复注册为断言（直接中止进程），普通测试无法捕获，跳过
}

void testSystemStartRollback() {
    resetEvents();
    ow::life::SystemManager manager;
    manager.add<SystemA>();
    manager.add<FailingStart>();

    bool threw = false;
    try {
        manager.start();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "启动失败应传播原异常");
    check(!manager.started(), "失败后状态未启动");
    check(g_events == std::vector<std::string>({"A.start", "A.stop"}),
          "失败时应逆序回滚已启动系统");
}

void testSystemStopErrors() {
    resetEvents();
    ow::life::SystemManager manager;
    manager.add<FailingStop>();
    manager.add<SystemB>();
    manager.start();
    resetEvents();  // 只观察关闭阶段的事件

    bool threw = false;
    try {
        manager.stop();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "关闭异常应重抛第一个");
    check(!manager.started(), "异常后状态仍复位");
    check(g_events == std::vector<std::string>({"B.stop", "FS.stop"}),
          "单个系统关闭失败不阻断其余系统关闭");
}

void testSystemPlainAndNoHook() {
    ow::life::SystemManager manager;
    auto& plain = manager.add<PlainSystem>();
    manager.start();  // 无钩子：生命周期调用为空操作
    check(plain.value_ == 5, "无钩子系统正常工作");
    manager.stop();

    manager.stop();  // 未启动时 stop 为空操作
    check(!manager.started(), "重复 stop 后状态正确");
}

void testSystemDestructorAutoStop() {
    resetEvents();
    {
        ow::life::SystemManager manager;
        manager.add<SystemA>();
        manager.start();
    }  // 析构：应自动 stop（触发 onStop）
    check(g_events == std::vector<std::string>({"A.start", "A.stop"}),
          "析构应自动关闭已启动系统");
}

} // namespace

int main() {
    testPoolBasics();
    testPoolRecycle();
    testPoolHooks();
    testPoolDestroyInForEach();
    testPoolClear();
    testPoolCreateRollback();
    testPoolStopThrowing();
    testPoolDestructor();
    testSystemOrder();
    testSystemAccessAndInjection();
    testSystemDuplicate();
    testSystemStartRollback();
    testSystemStopErrors();
    testSystemPlainAndNoHook();
    testSystemDestructorAutoStop();

    if (g_failures == 0) {
        std::fprintf(stderr, "[OK] 生命周期系统自检全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项检查失败\n", g_failures);
    return 1;
}
