// 虚拟摄像机实现：矩阵计算与窗口宽高比绑定。

#include "ow/gfx/camera.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include "ow/gfx/window.hpp"

namespace ow::gfx {

void Camera::setPerspective(float fov_y_degrees, float near_plane, float far_plane) noexcept {
    fov_y_degrees_ = fov_y_degrees;
    near_plane_ = near_plane;
    far_plane_ = far_plane;
    orthographic_ = false;
}

void Camera::setOrthographic(float view_height, float aspect) noexcept {
    orthographic_ = true;
    ortho_height_ = view_height;
    fallback_aspect_ = aspect;
    jitter_ = glm::vec2{0.0f};
}

bool Camera::orthographic() const noexcept {
    return orthographic_;
}

float Camera::orthoHeight() const noexcept {
    return ortho_height_;
}

void Camera::setPosition(const glm::vec3& position) noexcept {
    position_ = position;
}

void Camera::setTarget(const glm::vec3& target) noexcept {
    target_ = target;
}

void Camera::setUp(const glm::vec3& up) noexcept {
    up_ = up;
}

void Camera::bindToWindow(const Window& window) noexcept {
    window_ = &window;
}

void Camera::setAspectRatio(float aspect) noexcept {
    fallback_aspect_ = aspect;
}

glm::mat4 Camera::viewMatrix() const noexcept {
    return glm::lookAt(position_, target_, up_);
}

glm::mat4 Camera::projectionMatrix() const noexcept {
    if (orthographic_) {
        // 2D 正交：屏幕中心为世界原点，+Y 向上；Z 范围足够覆盖默认 lookAt 视图
        const float half_height = ortho_height_ * 0.5f;
        const float half_width = half_height * aspectRatio();
        glm::mat4 projection =
            glm::ortho(-half_width, half_width, -half_height, half_height, -1000.0f, 1000.0f);
        projection[1][1] *= -1.0f;
        return projection;
    }
    glm::mat4 projection =
        glm::perspective(glm::radians(fov_y_degrees_), aspectRatio(), near_plane_, far_plane_);
    // GLM 产出 GL 约定的投影（NDC Y 向上），Vulkan 的 NDC Y 向下：
    // 翻转 Y 项，画面才正立；同时把投影后顶点的绕序翻正，
    // 与管线 frontFace=CCW 的背面剔除设置匹配。
    projection[1][1] *= -1.0f;
    // TAA 亚像素抖动：在 NDC 上平移投影（Y 已翻转，抖动也按屏幕向下为正）
    projection[2][0] += jitter_.x;
    projection[2][1] += jitter_.y;
    return projection;
}

void Camera::setJitter(const glm::vec2& ndc_offset) noexcept {
    jitter_ = ndc_offset;
}

glm::vec2 Camera::jitter() const noexcept {
    return jitter_;
}

float Camera::aspectRatio() const noexcept {
    if (window_ != nullptr) {
        const int width = window_->pixelWidth();
        const int height = window_->pixelHeight();
        if (width > 0 && height > 0) {
            return static_cast<float>(width) / static_cast<float>(height);
        }
    }
    return fallback_aspect_;
}

const glm::vec3& Camera::position() const noexcept {
    return position_;
}

const glm::vec3& Camera::target() const noexcept {
    return target_;
}

const glm::vec3& Camera::up() const noexcept {
    return up_;
}

float Camera::fovYDegrees() const noexcept {
    return fov_y_degrees_;
}

float Camera::nearPlane() const noexcept {
    return near_plane_;
}

float Camera::farPlane() const noexcept {
    return far_plane_;
}

} // namespace ow::gfx
