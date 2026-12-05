// 资产系统：命名资产表（共享所有权 + 类型校验）。
// v1 能力：按名字注册/查找共享资产，为导入管线、GUID、热重载预留挂点。
// 演化路径：GUID 与引用依赖图、异步加载、磁盘缓存都在本模块扩展，不改变使用方接口。
// 线程安全：无。主线程使用（资产加载的并发化留待资源系统成型时设计）。

#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <typeindex>
#include <unordered_map>

namespace ow::asset {

class AssetManager {
public:
    // 注册资产；同名重复注册会覆盖（返回 true 表示发生了覆盖）
    template <typename T>
    bool add(std::string_view name, std::shared_ptr<T> asset);

    // 查找；名字不存在或类型不符返回 nullptr
    template <typename T>
    [[nodiscard]] std::shared_ptr<T> find(std::string_view name) const;

    // 移除命名资产（丢弃注册表引用；最后一个引用释放时资产析构）。
    // 用于流送分块的按块资产所有权：卸载分块时释放其独有网格/材质。
    bool remove(std::string_view name) {
        return assets_.erase(std::string(name)) > 0U;
    }

    [[nodiscard]] bool contains(std::string_view name) const noexcept;
    [[nodiscard]] std::size_t count() const noexcept;

    // 遍历全部资产（编辑器资源浏览器/诊断用）；
    // 回调签名 void(const std::string& name, const std::type_index& type,
    //               const std::shared_ptr<void>& asset)
    template <typename F>
    void forEach(F&& fn) const;

private:
    struct Entry {
        std::shared_ptr<void> asset_;
        std::type_index type_;
    };

    std::unordered_map<std::string, Entry> assets_;
};

template <typename T>
bool AssetManager::add(std::string_view name, std::shared_ptr<T> asset) {
    auto [it, inserted] = assets_.insert_or_assign(std::string(name),
                                                   Entry{std::move(asset),
                                                         std::type_index(typeid(T))});
    (void)it;
    return !inserted;
}

template <typename T>
std::shared_ptr<T> AssetManager::find(std::string_view name) const {
    const auto it = assets_.find(std::string(name));
    if (it == assets_.end() || it->second.type_ != std::type_index(typeid(T))) {
        return nullptr;
    }
    return std::static_pointer_cast<T>(it->second.asset_);
}

inline bool AssetManager::contains(std::string_view name) const noexcept {
    return assets_.find(std::string(name)) != assets_.end();
}

template <typename F>
void AssetManager::forEach(F&& fn) const {
    for (const auto& [name, entry] : assets_) {
        fn(name, entry.type_, entry.asset_);
    }
}

inline std::size_t AssetManager::count() const noexcept {
    return assets_.size();
}

} // namespace ow::asset
