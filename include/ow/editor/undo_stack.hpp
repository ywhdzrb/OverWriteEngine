// 撤销/重做栈：编辑器命令历史。
// 语义：
//   - 调用方先执行操作，再 push(操作名, undo 动作, redo 动作)
//   - push 会截断当前位置之后的重做分支
//   - 容量上限（默认 100）：超出时丢弃最旧条目
// 线程安全：主线程使用。

#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace ow::editor {

class UndoStack {
public:
    using Action = std::function<void()>;

    // 记录一个已执行的操作
    void push(std::string name, Action undo, Action redo);

    void undo();
    void redo();

    [[nodiscard]] bool canUndo() const noexcept;
    [[nodiscard]] bool canRedo() const noexcept;
    [[nodiscard]] std::size_t undoCount() const noexcept;
    [[nodiscard]] std::size_t redoCount() const noexcept;
    // 栈顶可撤销/可重做的操作名（空栈返回空串）
    [[nodiscard]] std::string undoName() const;
    [[nodiscard]] std::string redoName() const;

    void clear();
    void setCapacity(std::size_t capacity) noexcept;

private:
    struct Entry {
        std::string name_;
        Action undo_;
        Action redo_;
    };

    std::vector<Entry> entries_;
    // entries_[0, cursor_) 可撤销；entries_[cursor_, size) 可重做
    std::size_t cursor_ = 0;
    std::size_t capacity_ = 100;
};

} // namespace ow::editor
