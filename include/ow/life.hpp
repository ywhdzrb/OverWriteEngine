// OverWriteEngine 生命周期与所有权系统。
// 职责：管理引擎内一切"有生死的东西"：
//       - Pool<T>       句柄化对象池：显式所有权 + 悬垂免疫 + 延迟回收（安全点 GC）
//       - SystemManager 子系统编排：注册、顺序启动、逆序关闭、失败回滚
// 扩展性（核心设计目标）：
//       - 零侵入接入：对象与系统均不要求继承任何基类，任意类型直接纳入管理
//       - 可选钩子：类型按需实现 onStart() / onStop() 成员，编译期概念检测，无需注册代码
//       - 预留演进：观察者通知、引用计数、依赖拓扑、热重载均可在不破坏现有类型的前提下叠加
// 线程安全：本模块不承诺线程安全，生命周期操作应在同一线程（通常主线程）串行调用。
// 依赖：仅标准库。

#pragma once

#include <cassert>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <typeindex>
#include <typeinfo>
#include <utility>
#include <vector>

namespace ow::life {

// 可选生命周期钩子检测。类型实现对应成员才会被调用，未实现者零开销跳过。
// 约定：成员函数无参、无返回值；不要标 noexcept——框架对异常有明确策略（见各容器契约）。
template <typename T>
concept HasOnStart = requires(T& value) { value.onStart(); };

template <typename T>
concept HasOnStop = requires(T& value) { value.onStop(); };

// 对象句柄：index 定位槽位，generation 防悬垂。默认构造的句柄永远无效。
// 句柄不持有对象：对象生死由所属 Pool 决定；池析构后所有句柄失效。
template <typename T>
struct Handle {
    std::uint32_t index = 0;
    std::uint32_t generation = 0;

    friend constexpr bool operator==(const Handle&, const Handle&) = default;
};

// 句柄化对象池（slot map 语义）：显式所有权 + 延迟回收。
// 生命周期：create() 构造并持有对象 → destroy() 标记销毁（get 立即失效，不再参与遍历）
//           → collect() 实际回收（onStop → 析构 → 槽位归还）
// 设计要点：
//   - 延迟回收意味着遍历、回调中 destroy 是安全的；主循环在安全点调用 collect()，
//     即得到"一趟批量 GC"的效果
//   - 代数机制让悬垂句柄可检测：槽位复用后旧句柄自动失效
//     （除非同一槽位复用 2^32 次后代数回卷，实际不可达）
//   - 析构时自动回收全部存活对象（onStop 照常触发），其后所有句柄失效
// 线程安全：无。单线程使用。
template <typename T>
class Pool {
public:
    Pool() = default;
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;
    Pool(Pool&&) = delete;
    Pool& operator=(Pool&&) = delete;
    ~Pool() { clear(); }

    // 创建对象：参数转发构造 T；若有 onStart 钩子，创建成功后随即调用。
    // onStart 抛异常时创建完全回滚（对象析构、槽位不占用），异常继续传播。
    template <typename... Args>
    [[nodiscard]] Handle<T> create(Args&&... args);

    // 标记销毁：句柄立即失效（get 返回 nullptr、遍历不再出现、存活计数减一）。
    // onStop 钩子与内存回收推迟到 collect()。对无效句柄为空操作（幂等）。
    void destroy(Handle<T> handle) noexcept;

    // 安全点回收：对全部已标记对象执行 onStop（若有）→ 析构 → 槽位归还。
    // onStop 抛出的异常被吞掉：钩子故障不允许阻止回收流程。
    void collect();

    // 立即回收全部：等价于对每个存活对象 destroy 后接一次 collect。
    void clear();

    // 按句柄取对象；句柄无效（已销毁 / 代数过期 / 越界 / 空句柄）返回 nullptr。
    [[nodiscard]] T* get(Handle<T> handle) noexcept;
    [[nodiscard]] const T* get(Handle<T> handle) const noexcept;

    // 遍历存活对象，回调签名 void(Handle<T>, T&)。
    // 回调内可安全 destroy 或 create（按索引推进，不受槽位增减影响）。
    template <typename F>
    void forEach(F&& fn);

    // const 版本：回调签名 void(Handle<T>, const T&)，只读遍历
    template <typename F>
    void forEach(F&& fn) const;

    // 逻辑存活对象数量（不含已 destroy 待回收者）
    [[nodiscard]] std::size_t aliveCount() const noexcept;

private:
    // 槽位状态：Free 空闲可复用；Alive 存活；Pending 已标记销毁待回收
    enum class SlotState : std::uint8_t { Free, Alive, Pending };

    struct Slot {
        std::optional<T> value;        // 对象存储：reset 即回收，emplace 即复用
        std::uint32_t generation = 1;  // 当前代数；回收时自增（句柄防悬垂的依据）
        SlotState state = SlotState::Free;
    };

    // 槽位经 unique_ptr 间接存储：vector 扩容时元素地址稳定，
    // 保证 get()/forEach 返回的指针在对象存活期间永远有效（不会因后续 create 而失效）。
    std::vector<std::unique_ptr<Slot>> slots_;
    std::vector<std::uint32_t> free_list_;  // 空闲槽位下标（LIFO 复用，倾向回填最近释放的槽）
    std::size_t alive_count_ = 0;
    std::size_t pending_count_ = 0;         // 待回收数量：collect 在无待回收项时零开销返回
};

template <typename T>
template <typename... Args>
Handle<T> Pool<T>::create(Args&&... args) {
    std::uint32_t index = 0;
    const bool is_new_slot = free_list_.empty();

    if (is_new_slot) {
        slots_.push_back(std::make_unique<Slot>());
        index = static_cast<std::uint32_t>(slots_.size() - 1);
    } else {
        index = free_list_.back();
    }

    Slot& slot = *slots_[index];
    try {
        slot.value.emplace(std::forward<Args>(args)...);
        if constexpr (HasOnStart<T>) {
            slot.value->onStart();
        }
    } catch (...) {
        // 创建失败：完全回滚，池状态与调用前一致
        slot.value.reset();
        if (is_new_slot) {
            slots_.pop_back();
        }
        throw;
    }

    if (!is_new_slot) {
        free_list_.pop_back();
    }
    slot.state = SlotState::Alive;
    ++alive_count_;
    return Handle<T>{index, slot.generation};
}

template <typename T>
void Pool<T>::destroy(Handle<T> handle) noexcept {
    if (handle.index >= slots_.size()) {
        return;
    }
    Slot& slot = *slots_[handle.index];
    if (slot.state != SlotState::Alive || slot.generation != handle.generation) {
        return;
    }
    slot.state = SlotState::Pending;
    --alive_count_;
    ++pending_count_;
}

template <typename T>
void Pool<T>::collect() {
    if (pending_count_ == 0) {
        return;
    }
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        Slot& slot = *slots_[i];
        if (slot.state != SlotState::Pending) {
            continue;
        }
        if constexpr (HasOnStop<T>) {
            try {
                slot.value->onStop();
            } catch (...) {
                // 回收流程必须走完：钩子异常被吞掉，对象照常析构、槽位照常归还
            }
        }
        slot.value.reset();
        slot.state = SlotState::Free;
        ++slot.generation;
        free_list_.push_back(static_cast<std::uint32_t>(i));
    }
    pending_count_ = 0;
}

template <typename T>
void Pool<T>::clear() {
    pending_count_ += alive_count_;
    for (const auto& slot_ptr : slots_) {
        if (slot_ptr->state == SlotState::Alive) {
            slot_ptr->state = SlotState::Pending;
        }
    }
    alive_count_ = 0;
    collect();
}

template <typename T>
T* Pool<T>::get(Handle<T> handle) noexcept {
    if (handle.index >= slots_.size()) {
        return nullptr;
    }
    Slot& slot = *slots_[handle.index];
    if (slot.state != SlotState::Alive || slot.generation != handle.generation) {
        return nullptr;
    }
    return &*slot.value;
}

template <typename T>
const T* Pool<T>::get(Handle<T> handle) const noexcept {
    if (handle.index >= slots_.size()) {
        return nullptr;
    }
    const Slot& slot = *slots_[handle.index];
    if (slot.state != SlotState::Alive || slot.generation != handle.generation) {
        return nullptr;
    }
    return &*slot.value;
}

template <typename T>
template <typename F>
void Pool<T>::forEach(F&& fn) {
    // 索引循环：每轮重新读取 size，回调中的 create（可能扩容）与 destroy（标 Pending）均安全
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        Slot& slot = *slots_[i];
        if (slot.state == SlotState::Alive) {
            std::forward<F>(fn)(Handle<T>{static_cast<std::uint32_t>(i), slot.generation},
                                *slot.value);
        }
    }
}

template <typename T>
template <typename F>
void Pool<T>::forEach(F&& fn) const {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        const Slot& slot = *slots_[i];
        if (slot.state == SlotState::Alive) {
            std::forward<F>(fn)(Handle<T>{static_cast<std::uint32_t>(i), slot.generation},
                                *slot.value);
        }
    }
}

template <typename T>
std::size_t Pool<T>::aliveCount() const noexcept {
    return alive_count_;
}

// 子系统生命周期编排：注册 → 顺序启动 → 逆序关闭。
// - 系统为任意类型（零侵入）；可选实现 onStart() / onStop() 钩子
// - add() 的构造参数可注入此前已注册系统的引用（依赖注入的自然顺序）
// - start() 失败自动回滚：已启动系统逆序 onStop（回滚中的异常被吞），原异常继续传播
// - stop() 尽力关闭全部：单个 onStop 抛异常不阻断其余系统关闭，全部完成后重抛第一个异常
// - 析构时若仍处于启动状态，自动尽力关闭（吞异常）
// 线程安全：无。单线程使用。
class SystemManager {
public:
    SystemManager() = default;
    SystemManager(const SystemManager&) = delete;
    SystemManager& operator=(const SystemManager&) = delete;
    SystemManager(SystemManager&&) = delete;
    SystemManager& operator=(SystemManager&&) = delete;
    ~SystemManager();

    // 注册并构造系统。构造参数转发给 T。
    // 重复注册同一类型、或 start 之后注册：视为编程错误，断言 + 抛 std::logic_error。
    template <typename T, typename... Args>
    T& add(Args&&... args);

    // 查找系统；未注册返回 nullptr
    template <typename T>
    [[nodiscard]] T* find() noexcept;
    template <typename T>
    [[nodiscard]] const T* find() const noexcept;

    // 取系统引用；未注册视为编程错误，断言 + 抛 std::logic_error
    template <typename T>
    [[nodiscard]] T& get();
    template <typename T>
    [[nodiscard]] const T& get() const;

    // 是否处于启动状态
    [[nodiscard]] bool started() const noexcept;

    // 按注册顺序启动全部系统
    void start();

    // 逆序关闭全部系统；未启动时为空操作
    void stop();

private:
    // 类型擦除条目：让异构系统进入同一容器并保留注册顺序
    struct Entry {
        virtual ~Entry() = default;
        virtual std::type_index type() const noexcept = 0;
        virtual void start() = 0;
        virtual void stop() = 0;
    };

    template <typename T>
    struct TypedEntry final : Entry {
        T value_;

        template <typename... Args>
        explicit TypedEntry(Args&&... args) : value_(std::forward<Args>(args)...) {}

        std::type_index type() const noexcept override { return std::type_index(typeid(T)); }

        void start() override {
            if constexpr (HasOnStart<T>) {
                value_.onStart();
            }
        }

        void stop() override {
            if constexpr (HasOnStop<T>) {
                value_.onStop();
            }
        }
    };

    std::vector<std::unique_ptr<Entry>> entries_;  // 注册顺序即启动顺序
    bool started_ = false;
};

template <typename T, typename... Args>
T& SystemManager::add(Args&&... args) {
    assert(!started_ && "SystemManager: start 之后禁止注册系统");
    assert(find<T>() == nullptr && "SystemManager: 系统已注册，禁止重复 add");
    if (started_) {
        throw std::logic_error("SystemManager: start 之后禁止注册系统");
    }
    if (find<T>() != nullptr) {
        throw std::logic_error("SystemManager: 系统已注册，禁止重复 add");
    }

    auto entry = std::make_unique<TypedEntry<T>>(std::forward<Args>(args)...);
    T& reference = entry->value_;
    entries_.push_back(std::move(entry));
    return reference;
}

template <typename T>
T* SystemManager::find() noexcept {
    const std::type_index wanted(typeid(T));
    for (auto& entry : entries_) {
        if (entry->type() == wanted) {
            return &static_cast<TypedEntry<T>*>(entry.get())->value_;
        }
    }
    return nullptr;
}

template <typename T>
const T* SystemManager::find() const noexcept {
    const std::type_index wanted(typeid(T));
    for (const auto& entry : entries_) {
        if (entry->type() == wanted) {
            return &static_cast<const TypedEntry<T>*>(entry.get())->value_;
        }
    }
    return nullptr;
}

template <typename T>
T& SystemManager::get() {
    T* found = find<T>();
    assert(found != nullptr && "SystemManager: 系统未注册");
    if (found == nullptr) {
        throw std::logic_error("SystemManager: 系统未注册");
    }
    return *found;
}

template <typename T>
const T& SystemManager::get() const {
    const T* found = find<T>();
    assert(found != nullptr && "SystemManager: 系统未注册");
    if (found == nullptr) {
        throw std::logic_error("SystemManager: 系统未注册");
    }
    return *found;
}

} // namespace ow::life
