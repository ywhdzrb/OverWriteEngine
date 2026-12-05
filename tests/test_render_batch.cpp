// 渲染批处理逻辑自检：实例化分组、LOD 距离选择、边界条件。
// 运行方式：ctest --test-dir build -R test_render_batch --output-on-failure

#include <ow/gfx/render_batch.hpp>

#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

ow::gfx::InstanceKey key(std::uintptr_t mesh, std::uintptr_t material) {
    return ow::gfx::InstanceKey{mesh, material};
}

} // namespace

int main() {
    using namespace ow::gfx;

    // 1. 分组：相同 key 合并、组序按首次出现
    {
        const std::vector<InstanceKey> keys = {
            key(1, 1), key(2, 2), key(1, 1), key(1, 1), key(2, 2), key(3, 3),
        };
        std::vector<InstanceGroup> groups;
        buildInstanceGroups(keys, 2, groups);
        check(groups.size() == 2, "两组达到实例化阈值");
        check(groups[0].key_.mesh_ == 1 && groups[0].items_.size() == 3, "第一组三个实例");
        check(groups[0].items_[0] == 0 && groups[0].items_[1] == 2 && groups[0].items_[2] == 3,
              "第一组索引正确");
        check(groups[1].key_.mesh_ == 2 && groups[1].items_.size() == 2, "第二组两个实例");
        check(groups[1].items_[0] == 1 && groups[1].items_[1] == 4, "第二组索引正确");
    }

    // 2. 阈值过滤：单实例组不输出
    {
        const std::vector<InstanceKey> keys = {key(1, 1), key(2, 2), key(1, 1)};
        std::vector<InstanceGroup> groups;
        buildInstanceGroups(keys, 2, groups);
        check(groups.size() == 1, "单实例组被过滤");
        check(groups[0].key_.mesh_ == 1, "保留成组的网格");
        buildInstanceGroups(keys, 3, groups);
        check(groups.empty(), "未达更高阈值时无组");
    }

    // 3. 全唯一与空输入
    {
        const std::vector<InstanceKey> unique = {key(1, 1), key(2, 2), key(3, 3)};
        std::vector<InstanceGroup> groups;
        buildInstanceGroups(unique, 2, groups);
        check(groups.empty(), "全唯一输入无实例化组");
        buildInstanceGroups({}, 2, groups);
        check(groups.empty(), "空输入无组");
    }

    // 4. 材质不同不合并（同网格不同材质）
    {
        const std::vector<InstanceKey> keys = {key(7, 1), key(7, 2), key(7, 1)};
        std::vector<InstanceGroup> groups;
        buildInstanceGroups(keys, 2, groups);
        check(groups.size() == 1 && groups[0].key_.material_ == 1, "同网格不同材质不合并");
    }

    // 5. 复用输出容器：旧内容被清空
    {
        std::vector<InstanceGroup> groups;
        groups.push_back(InstanceGroup{});
        buildInstanceGroups({}, 2, groups);
        check(groups.empty(), "输出容器复用前清空");
    }

    // 6. LOD 选择：边界、越界、空
    {
        const std::vector<float> distances = {10.0f, 20.0f, 40.0f};
        check(selectLod(distances, 0.0f) == 0, "近距离选 LOD0");
        check(selectLod(distances, 10.0f) == 0, "LOD0 边界含等号");
        check(selectLod(distances, 10.01f) == 1, "超过 LOD0 距离选 LOD1");
        check(selectLod(distances, 20.0f) == 1, "LOD1 边界含等号");
        check(selectLod(distances, 25.0f) == 2, "超过 LOD1 距离选 LOD2");
        check(selectLod(distances, 1000.0f) == 2, "超出全部阈值取最后一级");
        check(selectLod(distances, -5.0f) == 0, "负距离取最近级");
        check(selectLod({}, 5.0f) == 0, "空 LOD 列表返回 0");
        check(selectLod(std::vector<float>{12.0f}, 100.0f) == 0, "单级 LOD 恒为 0");
    }

    if (g_failures == 0) {
        std::printf("[OK] render_batch 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
