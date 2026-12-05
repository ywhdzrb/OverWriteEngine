// 撤销/重做栈实现：分支截断、容量限制、LIFO 执行。

#include "ow/editor/undo_stack.hpp"

#include <utility>

namespace ow::editor {

void UndoStack::push(std::string name, Action undo, Action redo) {
    // 截断重做分支
    if (entries_.size() > cursor_) {
        entries_.resize(cursor_);
    }
    entries_.push_back(Entry{std::move(name), std::move(undo), std::move(redo)});
    cursor_ = entries_.size();

    // 容量限制：丢弃最旧条目
    if (capacity_ > 0 && entries_.size() > capacity_) {
        const std::size_t drop = entries_.size() - capacity_;
        entries_.erase(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(drop));
        cursor_ -= drop;
    }
}

void UndoStack::undo() {
    if (cursor_ == 0) {
        return;
    }
    --cursor_;
    if (entries_[cursor_].undo_) {
        entries_[cursor_].undo_();
    }
}

void UndoStack::redo() {
    if (cursor_ >= entries_.size()) {
        return;
    }
    if (entries_[cursor_].redo_) {
        entries_[cursor_].redo_();
    }
    ++cursor_;
}

bool UndoStack::canUndo() const noexcept {
    return cursor_ > 0;
}

bool UndoStack::canRedo() const noexcept {
    return cursor_ < entries_.size();
}

std::size_t UndoStack::undoCount() const noexcept {
    return cursor_;
}

std::size_t UndoStack::redoCount() const noexcept {
    return entries_.size() - cursor_;
}

std::string UndoStack::undoName() const {
    return cursor_ > 0 ? entries_[cursor_ - 1].name_ : std::string();
}

std::string UndoStack::redoName() const {
    return cursor_ < entries_.size() ? entries_[cursor_].name_ : std::string();
}

void UndoStack::clear() {
    entries_.clear();
    cursor_ = 0;
}

void UndoStack::setCapacity(std::size_t capacity) noexcept {
    capacity_ = capacity;
    if (capacity_ > 0 && entries_.size() > capacity_) {
        const std::size_t drop = entries_.size() - capacity_;
        entries_.erase(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(drop));
        cursor_ -= drop;
    }
}

} // namespace ow::editor
