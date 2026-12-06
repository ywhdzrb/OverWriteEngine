// 总便捷头编译测试：只 include <ow/ow.hpp>，验证所有公共头可共存且类型可用。
// 纯 CPU，无窗口；链接 ow_engine 以保证公共符号可用。

#include <ow/ow.hpp>

#include <type_traits>

int main() {
    static_assert(__cplusplus >= 202002L);
    static_assert(std::is_default_constructible_v<ow::scene::Scene>);
    static_assert(std::is_default_constructible_v<ow::gfx::Camera>);
    static_assert(std::is_default_constructible_v<ow::gfx::Material>);
    static_assert(std::is_default_constructible_v<ow::asset::AssetManager>);
    static_assert(std::is_default_constructible_v<ow::editor::UndoStack>);

    ow::gfx::Camera camera;
    camera.setPerspective(60.0f, 0.1f, 1000.0f);
    ow::scene::Scene scene;
    const auto handle = scene.createEntity();
    ow::scene::Entity* entity = scene.getEntity(handle);
    entity->add<ow::gfx::MeshComponent>();
    ow::asset::AssetManager assets;
    assets.add("mesh", std::shared_ptr<ow::gfx::Mesh>{});

    if (ow::version().empty()) {
        return 1;
    }
    return 0;
}
