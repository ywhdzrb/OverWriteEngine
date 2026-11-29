// 静态网格批处理自检：顶点/索引数量、变换烘焙、法线变换（纯 CPU）。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/gfx/mesh_batcher.hpp>

#include <cmath>
#include <cstdio>

#include <glm/gtc/matrix_transform.hpp>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

ow::gfx::MeshData makeQuad() {
    ow::gfx::MeshData data;
    data.vertices_ = {
        {{-0.5f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}},
        {{0.5f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f, 1.0f}},
        {{0.5f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, {1.0f, 1.0f, 1.0f}},
        {{-0.5f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f, 1.0f}},
    };
    data.indices_ = {0, 2, 1, 0, 3, 2};
    return data;
}

} // namespace

int main() {
    const ow::gfx::MeshData quad = makeQuad();

    // 1. 两个实例：顶点/索引翻倍，索引偏移正确
    {
        ow::gfx::MeshBatcher batcher;
        batcher.add(quad, glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, 0.0f}));
        batcher.add(quad, glm::translate(glm::mat4(1.0f), {2.0f, 0.0f, 0.0f}));
        check(batcher.instanceCount() == 2, "实例计数为 2");
        const ow::gfx::MeshData merged = batcher.take();
        check(merged.vertices_.size() == 8, "合并后 8 顶点");
        check(merged.indices_.size() == 12, "合并后 12 索引");
        check(merged.indices_[6] >= 4, "第二个实例索引已偏移");
        check(batcher.empty(), "take 后批处理清空");
        check(std::abs(merged.vertices_[4].position_.x - 1.5f) < 1e-5f,
              "平移烘焙到顶点");
    }

    // 2. 旋转/缩放：法线保持单位长度
    {
        ow::gfx::MeshBatcher batcher;
        glm::mat4 transform = glm::translate(glm::mat4(1.0f), {1.0f, 2.0f, 3.0f});
        transform = glm::rotate(transform, 0.7f, {0.0f, 1.0f, 0.0f});
        transform = glm::scale(transform, {2.0f, 0.5f, 1.0f});
        batcher.add(quad, transform);
        const ow::gfx::MeshData merged = batcher.take();
        for (const auto& vertex : merged.vertices_) {
            check(std::abs(glm::length(vertex.normal_) - 1.0f) < 1e-4f, "法线归一化");
        }
    }

    // 3. 空输入忽略
    {
        ow::gfx::MeshBatcher batcher;
        batcher.add({}, glm::mat4(1.0f));
        check(batcher.empty(), "空网格不产生实例");
    }

    if (g_failures == 0) {
        std::printf("[OK] 网格批处理全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
