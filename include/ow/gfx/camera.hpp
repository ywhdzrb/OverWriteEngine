// 虚拟摄像机：视图/投影矩阵与窗口绑定。
// 深度约定：Vulkan 0..1（GLM_FORCE_DEPTH_ZERO_TO_ONE，由构建系统注入）；右手系。
// 约束：bindToWindow 后窗口必须比摄像机寿命长（仅存引用，不拥有）。

#pragma once

#ifndef GLM_FORCE_DEPTH_ZERO_TO_ONE
#error "需要 GLM_FORCE_DEPTH_ZERO_TO_ONE（由 CMake 注入）：Vulkan 深度范围为 0..1"
#endif

#include <glm/glm.hpp>

namespace ow::gfx {

class Window;

// 透视虚拟摄像机。投影宽高比默认取绑定窗口的像素尺寸，
// 窗口缩放时自动跟随，无需手动更新。
class Camera {
public:
    // 投影参数：垂直视场角（度）、近/远平面（正值）
    void setPerspective(float fov_y_degrees, float near_plane, float far_plane) noexcept;

    // 正交投影（2D）：view_height 为可见世界高度，宽度由宽高比推导；
    // 世界 (0,0) 位于屏幕中心，+Y 向上。之后调用 setPerspective 可切回透视。
    void setOrthographic(float view_height, float aspect) noexcept;
    [[nodiscard]] bool orthographic() const noexcept;
    [[nodiscard]] float orthoHeight() const noexcept;

    void setPosition(const glm::vec3& position) noexcept;
    void setTarget(const glm::vec3& target) noexcept;
    void setUp(const glm::vec3& up) noexcept;

    // 绑定到窗口：投影宽高比此后取自窗口像素尺寸
    void bindToWindow(const Window& window) noexcept;

    // 未绑定窗口（或窗口尺寸暂不可用）时使用的宽高比，默认 16:9
    void setAspectRatio(float aspect) noexcept;

    // 亚像素抖动（NDC 偏移）：TAA 每帧设置，投影矩阵叠加该偏移；
    // 非 TAA 场景保持 0。
    void setJitter(const glm::vec2& ndc_offset) noexcept;
    [[nodiscard]] glm::vec2 jitter() const noexcept;

    [[nodiscard]] glm::mat4 viewMatrix() const noexcept;
    [[nodiscard]] glm::mat4 projectionMatrix() const noexcept;
    [[nodiscard]] float aspectRatio() const noexcept;
    [[nodiscard]] const glm::vec3& position() const noexcept;
    [[nodiscard]] const glm::vec3& target() const noexcept;
    [[nodiscard]] const glm::vec3& up() const noexcept;
    [[nodiscard]] float fovYDegrees() const noexcept;
    [[nodiscard]] float nearPlane() const noexcept;
    [[nodiscard]] float farPlane() const noexcept;

private:
    glm::vec3 position_{0.0f, 0.0f, 3.0f};
    glm::vec3 target_{0.0f, 0.0f, 0.0f};
    glm::vec3 up_{0.0f, 1.0f, 0.0f};
    float fov_y_degrees_ = 60.0f;
    float near_plane_ = 0.1f;
    float far_plane_ = 1000.0f;
    glm::vec2 jitter_{0.0f};
    float fallback_aspect_ = 16.0f / 9.0f;
    bool orthographic_ = false;
    float ortho_height_ = 10.0f;
    const Window* window_ = nullptr;
};

} // namespace ow::gfx
