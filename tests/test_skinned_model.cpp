// 骨骼模型导入自检：骨架拓扑、关节重映射、逆绑定、动画采样与蒙皮结果。
// 运行方式：ctest --test-dir build -R test_skinned_model --output-on-failure

#include <ow/anim/animator.hpp>
#include <ow/anim/skeleton.hpp>
#include <ow/gfx/skinned_model.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool near(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

bool near(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) {
    return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}

} // namespace

int main() {
    const std::string path = std::string(OW_ASSET_DIR) + "/models/AnimatedQuad.gltf";

    ow::gfx::SkeletalModel model;
    try {
        model = ow::gfx::loadSkeletalModel(path);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 加载失败：%s\n", error.what());
        return 1;
    }

    // 1. 骨架拓扑与绑定数据
    {
        const ow::anim::Skeleton& skeleton = model.skeleton_;
        check(skeleton.boneCount() == 2, "骨骼数量为 2");
        check(skeleton.valid(), "骨骼拓扑合法");
        check(skeleton.findBone("root") == 0, "根骨骼名字映射");
        check(skeleton.findBone("child") == 1, "子骨骼名字映射");
        check(skeleton.bone(0).parent_ == -1, "根骨骼无父级");
        check(skeleton.bone(1).parent_ == 0, "子骨骼父索引正确");
        check(near(skeleton.bone(1).rest_translation_, glm::vec3(0.0f, 1.0f, 0.0f)),
              "子骨骼 rest 平移");
        check(near(glm::vec3(skeleton.bone(1).inverse_bind_[3]),
                   glm::vec3(0.0f, -1.0f, 0.0f)), "子骨骼逆绑定矩阵");
    }

    // 2. 网格与关节重映射
    {
        check(model.parts_.size() == 1, "一个网格块");
        const ow::gfx::SkinnedPart& part = model.parts_.front();
        check(part.vertices_.size() == 4, "四个顶点");
        check(part.indices_.size() == 6, "六个索引");
        check(part.vertices_[0].joints_.x == 0, "底部顶点绑根骨骼");
        check(part.vertices_[2].joints_.x == 1, "顶部顶点绑子骨骼");
        check(near(part.vertices_[0].weights_.x, 1.0f), "顶点权重归一");
        check(near(part.material_.base_color_.x, 0.8f), "材质基色导入");
        check(near(part.material_.roughness_, 0.7f), "材质粗糙度导入");
    }

    // 3. 动画剪辑导入与采样
    {
        check(model.clips_.size() == 1, "一个动画剪辑");
        if (!model.clips_.empty()) {
            const ow::anim::AnimationClip& clip = model.clips_.front();
            check(clip.name() == "wave", "剪辑名字");
            check(near(clip.duration(), 1.0f), "剪辑时长");
            check(clip.loop(), "默认循环");
            check(clip.valid(), "剪辑数据合法");
            check(clip.channelCount() == 2, "剪辑覆盖全部骨骼");

            ow::anim::Pose pose;
            clip.sample(0.0f, pose);
            check(near(pose.translation(1), glm::vec3(0.0f, 1.0f, 0.0f)), "起始姿态为 rest");

            clip.sample(0.5f, pose);
            const glm::vec3 mid_axis = pose.rotation(0) * glm::vec3(1.0f, 0.0f, 0.0f);
            check(near(mid_axis.x, std::cos(glm::radians(45.0f)), 1e-3f), "中点旋转插值");

            clip.sample(1.0f, pose);
            const glm::vec3 wrap_axis = pose.rotation(0) * glm::vec3(1.0f, 0.0f, 0.0f);
            check(near(wrap_axis.x, 1.0f, 1e-3f), "循环剪辑时长整点回绕到起点");

            clip.sample(0.999f, pose);
            std::vector<glm::mat4> matrices;
            check(ow::anim::computeSkinningMatrices(model.skeleton_, pose, matrices),
                  "蒙皮矩阵计算");
            // 蒙皮矩阵作用于绑定姿势顶点：顶部顶点 (0.5,1,0) 绕根旋转 90 度后到 (-1,0.5,0)
            const glm::vec4 skinned = matrices[1] * glm::vec4(0.5f, 1.0f, 0.0f, 1.0f);
            check(near(glm::vec3(skinned), glm::vec3(-1.0f, 0.5f, 0.0f), 2e-3f),
                  "蒙皮矩阵把绑定顶点变换到旋转后位置");
        }
    }

    // 4. 无 skin 模型应拒绝
    {
        bool thrown = false;
        try {
            (void)ow::gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) + "/models/Monkey.glb");
        } catch (const std::runtime_error&) {
            thrown = true;
        }
        check(thrown, "无 skin 模型抛异常");
    }

    // 5. 三骨骼手臂资产：关节重映射、动画通道与蒙皮位置
    {
        const ow::gfx::SkeletalModel chain =
            ow::gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) + "/models/AnimatedChain.gltf");
        check(chain.skeleton_.boneCount() == 3, "手臂骨骼数量");
        check(chain.skeleton_.valid(), "手臂骨骼拓扑");
        check(chain.parts_.size() == 1, "手臂网格块数量");
        check(chain.parts_[0].vertices_.size() == 72, "手臂顶点数");
        check(chain.parts_[0].indices_.size() == 108, "手臂索引数");
        check(chain.clips_.size() == 1, "手臂剪辑数");

        // 每段 24 顶点（6 面 × 4），关节索引应为 0/1/2
        check(chain.parts_[0].vertices_[0].joints_.x == 0, "第一段绑根骨骼");
        check(chain.parts_[0].vertices_[24].joints_.x == 1, "第二段绑中段骨骼");
        check(chain.parts_[0].vertices_[48].joints_.x == 2, "第三段绑末端骨骼");

        const ow::anim::AnimationClip& clip = chain.clips_.front();
        check(near(clip.duration(), 2.0f), "手臂动画时长");
        ow::anim::Pose pose;
        clip.sample(1.0f, pose);
        // t=1：root 30°、mid 60°、tip 90°，链向 -X 弯曲
        std::vector<glm::mat4> matrices;
        check(ow::anim::computeSkinningMatrices(chain.skeleton_, pose, matrices),
              "手臂蒙皮矩阵计算");
        // 末段绑定顶点 (0,0.5,0)（绑定世界位置 (0,2.5,0)）应弯曲到左上方
        const glm::vec3 tip_point = glm::vec3(matrices[2] * glm::vec4(0.0f, 0.5f, 0.0f, 1.0f));
        check(tip_point.x < -1.0f, "弯曲后末端向 -X 偏移");
        check(tip_point.y > 2.0f && tip_point.y < 2.8f, "弯曲后末端高度接近绑定位置");

        // 动画器运行时输出必须与直接采样一致（渲染读的是 animator.pose()）
        ow::anim::Animator animator;
        animator.setBoneCount(chain.skeleton_.boneCount());
        animator.play(&clip, 0.0f);
        animator.update(1.0f);
        std::vector<glm::mat4> animated_matrices;
        check(ow::anim::computeSkinningMatrices(chain.skeleton_, animator.pose(),
                                                animated_matrices),
              "动画器姿态可计算蒙皮");
        const glm::vec3 animated_tip =
            glm::vec3(animated_matrices[2] * glm::vec4(0.0f, 0.5f, 0.0f, 1.0f));
        check(near(animated_tip.x, tip_point.x, 1e-3f) &&
                  near(animated_tip.y, tip_point.y, 1e-3f),
              "动画器输出与直接采样一致");
        check(near(animator.pose().translation(1), glm::vec3(0.0f, 1.0f, 0.0f)),
              "动画器保留骨骼 rest 平移");
    }

    // 7. FBX 骨骼模型（Blender 从 AnimatedChain.gltf 导出）
    {
        const ow::gfx::SkeletalModel fbx =
            ow::gfx::loadFbxSkeletalModel(std::string(OW_ASSET_DIR) + "/models/FbxArm.fbx");
        check(fbx.skeleton_.boneCount() >= 3, "FBX 骨骼数量");
        check(fbx.skeleton_.valid(), "FBX 骨骼拓扑");
        check(!fbx.parts_.empty(), "FBX 网格块存在");
        check(!fbx.clips_.empty(), "FBX 动画剪辑存在");
        if (!fbx.clips_.empty()) {
            const ow::anim::AnimationClip& clip = fbx.clips_.front();
            check(clip.valid(), "FBX 剪辑数据合法");
            check(clip.duration() > 0.5f, "FBX 剪辑时长有效");
            ow::anim::Pose pose;
            clip.sample(clip.duration() * 0.5f, pose);
            check(pose.boneCount() == fbx.skeleton_.boneCount(), "FBX 姿态骨骼数一致");
            std::vector<glm::mat4> matrices;
            check(ow::anim::computeSkinningMatrices(fbx.skeleton_, pose, matrices),
                  "FBX 蒙皮矩阵计算");
        }
        if (!fbx.parts_.empty()) {
            const ow::gfx::SkinnedPart& part = fbx.parts_.front();
            check(part.vertices_.size() >= 3, "FBX 顶点数量");
            check(part.indices_.size() >= 3, "FBX 索引数量");
            // 顶点关节索引应落在骨骼范围内
            bool joints_valid = true;
            for (const ow::gfx::SkinnedVertex& vertex : part.vertices_) {
                for (int k = 0; k < 4; ++k) {
                    if (vertex.joints_[k] >= fbx.skeleton_.boneCount()) {
                        joints_valid = false;
                    }
                }
            }
            check(joints_valid, "FBX 顶点关节索引合法");
        }
    }

    // 8. FBX 材质贴图提取
    {
        const ow::gfx::SkeletalModel textured = ow::gfx::loadFbxSkeletalModel(
            std::string(OW_ASSET_DIR) + "/models/FbxArmTextured.fbx");
        check(!textured.parts_.empty(), "贴图 FBX 网格块存在");
        if (!textured.parts_.empty()) {
            const ow::gfx::ModelMaterial& material = textured.parts_.front().material_;
            check(material.albedo_image_ != nullptr, "FBX 基础色贴图已提取");
            if (material.albedo_image_ != nullptr) {
                check(material.albedo_image_->width_ > 0 &&
                          material.albedo_image_->height_ > 0,
                      "FBX 贴图尺寸有效");
                const auto& pixels = material.albedo_image_->pixels_;
                check(pixels.size() ==
                          static_cast<std::size_t>(material.albedo_image_->width_) *
                              material.albedo_image_->height_ * 4,
                      "FBX 贴图像素数量");
                bool has_red = false;
                bool has_bright = false;
                for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
                    const int r = static_cast<int>(pixels[i]);
                    const int g = static_cast<int>(pixels[i + 1]);
                    const int b = static_cast<int>(pixels[i + 2]);
                    if (r > g + 50 && r > b + 50) {
                        has_red = true;
                    }
                    if (r > 200 && g > 200 && b > 200) {
                        has_bright = true;
                    }
                }
                check(has_red, "FBX 贴图包含红色格子像素");
                check(has_bright, "FBX 贴图包含亮色格子像素");
            }
        }
    }

    // 9. FBX 法线/ORM 贴图
    {
        const ow::gfx::SkeletalModel pbr = ow::gfx::loadFbxSkeletalModel(
            std::string(OW_ASSET_DIR) + "/models/FbxArmPbr.fbx");
        check(!pbr.parts_.empty(), "PBR FBX 网格块存在");
        if (!pbr.parts_.empty()) {
            const ow::gfx::ModelMaterial& material = pbr.parts_.front().material_;
            check(material.normal_image_ != nullptr, "FBX 法线贴图已提取");
            check(material.metallic_roughness_image_ != nullptr, "FBX ORM 贴图已合成");
            if (material.normal_image_ != nullptr) {
                const auto& pixels = material.normal_image_->pixels_;
                int bright_blue = 0;
                int total = 0;
                for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
                    ++total;
                    if (static_cast<int>(pixels[i + 2]) > 128) {
                        ++bright_blue;
                    }
                }
                check(total > 0 && bright_blue * 2 > total, "法线贴图 B 通道主导");
            }
            if (material.metallic_roughness_image_ != nullptr) {
                const auto& pixels = material.metallic_roughness_image_->pixels_;
                check(pixels.size() >= 4, "ORM 贴图像素存在");
                const int r = static_cast<int>(pixels[0]);
                const int g = static_cast<int>(pixels[1]);
                const int b = static_cast<int>(pixels[2]);
                check(r >= 250, "ORM R 通道 AO 占位");
                check(g >= 70 && g <= 85, "ORM G 通道 roughness 值");
                check(b >= 180 && b <= 200, "ORM B 通道 metalness 值");
            }
        }
    }

    if (g_failures == 0) {
        std::printf("[OK] skinned_model 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
