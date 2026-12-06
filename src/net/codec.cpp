// 网络包编解码实现：固定小端布局，严格长度校验。
#include "ow/net/codec.hpp"

#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace ow::net {
namespace {

constexpr std::uint32_t kSnapshotMagic = 0x4F57534EU;  // "OWSN"
constexpr std::uint32_t kInputMagic = 0x4F57494EU;     // "OWIN"
constexpr std::uint16_t kVersion = 2;

void writeU16(std::vector<std::byte>& out, std::uint16_t value) {
    out.push_back(static_cast<std::byte>(value & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
}

void writeU32(std::vector<std::byte>& out, std::uint32_t value) {
    out.push_back(static_cast<std::byte>(value & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
}

void writeFloat(std::vector<std::byte>& out, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    writeU32(out, bits);
}

std::uint16_t readU16(std::span<const std::byte> data, std::size_t offset) {
    return static_cast<std::uint16_t>(
        std::to_integer<std::uint16_t>(data[offset]) |
        (std::to_integer<std::uint16_t>(data[offset + 1U]) << 8U));
}

std::uint32_t readU32(std::span<const std::byte> data, std::size_t offset) {
    return std::to_integer<std::uint32_t>(data[offset]) |
           (std::to_integer<std::uint32_t>(data[offset + 1U]) << 8U) |
           (std::to_integer<std::uint32_t>(data[offset + 2U]) << 16U) |
           (std::to_integer<std::uint32_t>(data[offset + 3U]) << 24U);
}

float readFloat(std::span<const std::byte> data, std::size_t offset) {
    const std::uint32_t bits = readU32(data, offset);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool finite(float value) {
    return std::isfinite(value);
}

} // namespace

std::vector<std::byte> encodeSnapshot(const WorldSnapshot& snapshot) {
    if (snapshot.entities_.size() > kMaxSnapshotEntities) {
        throw std::invalid_argument("快照实体数超过上限");
    }
    const std::size_t count = snapshot.entities_.size();
    std::unordered_set<std::uint32_t> ids;
    ids.reserve(count);
    for (const EntityState& entity : snapshot.entities_) {
        if (!ids.insert(entity.id_).second) {
            throw std::invalid_argument("快照实体 ID 重复");
        }
    }
    std::vector<std::byte> out;
    out.reserve(20U + count * 44U);
    writeU32(out, kSnapshotMagic);
    writeU16(out, kVersion);
    writeU16(out, 0);
    writeU32(out, snapshot.tick_);
    writeU32(out, snapshot.acknowledged_input_);
    writeU32(out, static_cast<std::uint32_t>(count));
    for (std::size_t i = 0; i < count; ++i) {
        const EntityState& entity = snapshot.entities_[i];
        writeU32(out, entity.id_);
        writeFloat(out, entity.position_.x);
        writeFloat(out, entity.position_.y);
        writeFloat(out, entity.position_.z);
        writeFloat(out, entity.rotation_.w);
        writeFloat(out, entity.rotation_.x);
        writeFloat(out, entity.rotation_.y);
        writeFloat(out, entity.rotation_.z);
        writeFloat(out, entity.scale_.x);
        writeFloat(out, entity.scale_.y);
        writeFloat(out, entity.scale_.z);
    }
    return out;
}

std::optional<WorldSnapshot> decodeSnapshot(std::span<const std::byte> data) {
    if (data.size() < 20U || readU32(data, 0) != kSnapshotMagic ||
        readU16(data, 4) != kVersion) {
        return std::nullopt;
    }
    const std::uint32_t count = readU32(data, 16);
    if (count > kMaxSnapshotEntities) {
        return std::nullopt;
    }
    const std::size_t expected = 20U + static_cast<std::size_t>(count) * 44U;
    if (data.size() != expected) {
        return std::nullopt;
    }
    WorldSnapshot snapshot;
    snapshot.tick_ = readU32(data, 8);
    snapshot.acknowledged_input_ = readU32(data, 12);
    snapshot.entities_.reserve(count);
    std::unordered_set<std::uint32_t> ids;
    ids.reserve(count);
    std::size_t offset = 20U;
    for (std::uint32_t i = 0; i < count; ++i) {
        EntityState entity;
        entity.id_ = readU32(data, offset);
        if (!ids.insert(entity.id_).second) {
            return std::nullopt;  // 重复 ID 破坏按 ID 采样语义
        }
        entity.position_.x = readFloat(data, offset + 4U);
        entity.position_.y = readFloat(data, offset + 8U);
        entity.position_.z = readFloat(data, offset + 12U);
        entity.rotation_.w = readFloat(data, offset + 16U);
        entity.rotation_.x = readFloat(data, offset + 20U);
        entity.rotation_.y = readFloat(data, offset + 24U);
        entity.rotation_.z = readFloat(data, offset + 28U);
        entity.scale_.x = readFloat(data, offset + 32U);
        entity.scale_.y = readFloat(data, offset + 36U);
        entity.scale_.z = readFloat(data, offset + 40U);
        if (!finite(entity.position_.x) || !finite(entity.position_.y) ||
            !finite(entity.position_.z) || !finite(entity.rotation_.w) ||
            !finite(entity.rotation_.x) || !finite(entity.rotation_.y) ||
            !finite(entity.rotation_.z) || !finite(entity.scale_.x) ||
            !finite(entity.scale_.y) || !finite(entity.scale_.z)) {
            return std::nullopt;
        }
        const double qw = entity.rotation_.w;
        const double qx = entity.rotation_.x;
        const double qy = entity.rotation_.y;
        const double qz = entity.rotation_.z;
        const double rotation_length_squared =
            qw * qw + qx * qx + qy * qy + qz * qz;
        if (!std::isfinite(rotation_length_squared) ||
            rotation_length_squared < 1e-12) {
            entity.rotation_ = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        } else {
            const double inverse = 1.0 / std::sqrt(rotation_length_squared);
            entity.rotation_ = glm::quat(static_cast<float>(qw * inverse),
                                         static_cast<float>(qx * inverse),
                                         static_cast<float>(qy * inverse),
                                         static_cast<float>(qz * inverse));
        }
        snapshot.entities_.push_back(entity);
        offset += 44U;
    }
    return snapshot;
}

std::vector<std::byte> encodeInput(const InputCommand& command) {
    std::vector<std::byte> out;
    out.reserve(32U);
    writeU32(out, kInputMagic);
    writeU16(out, kVersion);
    writeU16(out, 0);
    writeU32(out, command.sequence_);
    writeFloat(out, command.move_.x);
    writeFloat(out, command.move_.y);
    writeFloat(out, command.yaw_delta_);
    writeFloat(out, command.pitch_delta_);
    writeU32(out, command.buttons_);
    return out;
}

std::optional<InputCommand> decodeInput(std::span<const std::byte> data) {
    if (data.size() != 32U || readU32(data, 0) != kInputMagic ||
        readU16(data, 4) != kVersion) {
        return std::nullopt;
    }
    InputCommand command;
    command.sequence_ = readU32(data, 8);
    command.move_.x = readFloat(data, 12);
    command.move_.y = readFloat(data, 16);
    command.yaw_delta_ = readFloat(data, 20);
    command.pitch_delta_ = readFloat(data, 24);
    command.buttons_ = readU32(data, 28);
    if (!finite(command.move_.x) || !finite(command.move_.y) ||
        !finite(command.yaw_delta_) || !finite(command.pitch_delta_)) {
        return std::nullopt;
    }
    return command;
}

} // namespace ow::net
