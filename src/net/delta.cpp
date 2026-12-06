// 快照增量编解码与应用：基线 tick + 每实体变化字段掩码 + 删除列表。
#include "ow/net/delta.hpp"

#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace ow::net {
namespace {

constexpr std::uint32_t kDeltaMagic = 0x4F57444CU;  // "OWDL"
constexpr std::uint16_t kDeltaVersion = 1;
constexpr std::size_t kDeltaHeaderBytes = 28;
constexpr std::size_t kMaxDatagramBytes = 65507;

void writeU8(std::vector<std::byte>& out, std::uint8_t value) {
    out.push_back(static_cast<std::byte>(value));
}

void writeU16(std::vector<std::byte>& out, std::uint16_t value) {
    writeU8(out, static_cast<std::uint8_t>(value & 0xFFU));
    writeU8(out, static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void writeU32(std::vector<std::byte>& out, std::uint32_t value) {
    writeU8(out, static_cast<std::uint8_t>(value & 0xFFU));
    writeU8(out, static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    writeU8(out, static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    writeU8(out, static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

void writeFloat(std::vector<std::byte>& out, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    writeU32(out, bits);
}

void writeVec3(std::vector<std::byte>& out, const glm::vec3& value) {
    writeFloat(out, value.x);
    writeFloat(out, value.y);
    writeFloat(out, value.z);
}

void writeQuat(std::vector<std::byte>& out, const glm::quat& value) {
    writeFloat(out, value.w);
    writeFloat(out, value.x);
    writeFloat(out, value.y);
    writeFloat(out, value.z);
}

std::uint8_t readU8(std::span<const std::byte> data, std::size_t offset) {
    return std::to_integer<std::uint8_t>(data[offset]);
}

std::uint16_t readU16(std::span<const std::byte> data, std::size_t offset) {
    return static_cast<std::uint16_t>(readU8(data, offset) |
                                      (static_cast<std::uint16_t>(readU8(data, offset + 1U))
                                       << 8U));
}

std::uint32_t readU32(std::span<const std::byte> data, std::size_t offset) {
    return static_cast<std::uint32_t>(readU8(data, offset)) |
           (static_cast<std::uint32_t>(readU8(data, offset + 1U)) << 8U) |
           (static_cast<std::uint32_t>(readU8(data, offset + 2U)) << 16U) |
           (static_cast<std::uint32_t>(readU8(data, offset + 3U)) << 24U);
}

float readFloat(std::span<const std::byte> data, std::size_t offset) {
    const std::uint32_t bits = readU32(data, offset);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool finiteVec3(const glm::vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

bool finiteQuat(const glm::quat& value) {
    return std::isfinite(value.w) && std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}

bool positionChanged(const glm::vec3& a, const glm::vec3& b) {
    return a.x != b.x || a.y != b.y || a.z != b.z;
}

bool rotationChanged(const glm::quat& a, const glm::quat& b) {
    return a.w != b.w || a.x != b.x || a.y != b.y || a.z != b.z;
}

bool scaleChanged(const glm::vec3& a, const glm::vec3& b) {
    return a.x != b.x || a.y != b.y || a.z != b.z;
}

std::size_t entityDeltaBytes(std::uint8_t mask) {
    std::size_t bytes = 8U;  // id + mask + 3 字节对齐
    if ((mask & kEntityFieldPosition) != 0U) {
        bytes += 12U;
    }
    if ((mask & kEntityFieldRotation) != 0U) {
        bytes += 16U;
    }
    if ((mask & kEntityFieldScale) != 0U) {
        bytes += 12U;
    }
    return bytes;
}

bool deltaIdsValid(const SnapshotDelta& delta) {
    std::unordered_set<std::uint32_t> ids;
    ids.reserve(delta.changed_.size() + delta.removed_.size());
    for (const EntityDelta& entity : delta.changed_) {
        if (entity.changed_ == 0U || (entity.changed_ & ~kEntityFieldAll) != 0U) {
            return false;
        }
        if (!ids.insert(entity.id_).second) {
            return false;
        }
        if (((entity.changed_ & kEntityFieldPosition) != 0U &&
             !finiteVec3(entity.position_)) ||
            ((entity.changed_ & kEntityFieldRotation) != 0U &&
             !finiteQuat(entity.rotation_)) ||
            ((entity.changed_ & kEntityFieldScale) != 0U && !finiteVec3(entity.scale_))) {
            return false;
        }
    }
    for (const std::uint32_t id : delta.removed_) {
        if (!ids.insert(id).second) {
            return false;
        }
    }
    return true;
}

void validateDeltaIds(const SnapshotDelta& delta) {
    if (!deltaIdsValid(delta)) {
        throw std::invalid_argument("增量实体 ID/字段掩码非法");
    }
}

} // namespace

SnapshotDelta makeSnapshotDelta(const WorldSnapshot& base, const WorldSnapshot& next) {
    std::unordered_set<std::uint32_t> next_ids;
    next_ids.reserve(next.entities_.size());
    for (const EntityState& entity : next.entities_) {
        if (!next_ids.insert(entity.id_).second) {
            throw std::invalid_argument("快照实体 ID 重复");
        }
    }
    std::unordered_map<std::uint32_t, const EntityState*> base_by_id;
    base_by_id.reserve(base.entities_.size());
    for (const EntityState& entity : base.entities_) {
        if (!base_by_id.emplace(entity.id_, &entity).second) {
            throw std::invalid_argument("基线快照实体 ID 重复");
        }
    }

    SnapshotDelta delta;
    delta.base_tick_ = base.tick_;
    delta.tick_ = next.tick_;
    delta.acknowledged_input_ = next.acknowledged_input_;
    delta.changed_.reserve(next.entities_.size());
    for (const EntityState& entity : next.entities_) {
        const auto found = base_by_id.find(entity.id_);
        if (found == base_by_id.end()) {
            EntityDelta change;
            change.id_ = entity.id_;
            change.changed_ = kEntityFieldAll;
            change.position_ = entity.position_;
            change.rotation_ = entity.rotation_;
            change.scale_ = entity.scale_;
            delta.changed_.push_back(change);
            continue;
        }
        const EntityState& previous = *found->second;
        std::uint8_t mask = 0U;
        if (positionChanged(previous.position_, entity.position_)) {
            mask |= kEntityFieldPosition;
        }
        if (rotationChanged(previous.rotation_, entity.rotation_)) {
            mask |= kEntityFieldRotation;
        }
        if (scaleChanged(previous.scale_, entity.scale_)) {
            mask |= kEntityFieldScale;
        }
        if (mask == 0U) {
            continue;
        }
        EntityDelta change;
        change.id_ = entity.id_;
        change.changed_ = mask;
        change.position_ = entity.position_;
        change.rotation_ = entity.rotation_;
        change.scale_ = entity.scale_;
        delta.changed_.push_back(change);
    }
    for (const EntityState& entity : base.entities_) {
        if (next_ids.find(entity.id_) == next_ids.end()) {
            delta.removed_.push_back(entity.id_);
        }
    }
    return delta;
}

std::optional<WorldSnapshot> applySnapshotDelta(const WorldSnapshot& base,
                                                const SnapshotDelta& delta) {
    if (base.tick_ != delta.base_tick_) {
        return std::nullopt;
    }
    if (!deltaIdsValid(delta)) {
        return std::nullopt;
    }

    std::unordered_map<std::uint32_t, const EntityState*> base_by_id;
    base_by_id.reserve(base.entities_.size());
    for (const EntityState& entity : base.entities_) {
        if (!base_by_id.emplace(entity.id_, &entity).second) {
            return std::nullopt;
        }
    }
    std::unordered_map<std::uint32_t, const EntityDelta*> changed_by_id;
    changed_by_id.reserve(delta.changed_.size());
    for (const EntityDelta& entity : delta.changed_) {
        if (!changed_by_id.emplace(entity.id_, &entity).second) {
            return std::nullopt;
        }
    }
    std::unordered_set<std::uint32_t> removed;
    removed.reserve(delta.removed_.size());
    for (const std::uint32_t id : delta.removed_) {
        if (!removed.insert(id).second) {
            return std::nullopt;
        }
    }
    for (const std::uint32_t id : delta.removed_) {
        if (base_by_id.find(id) == base_by_id.end()) {
            return std::nullopt;
        }
    }

    WorldSnapshot result;
    result.tick_ = delta.tick_;
    result.acknowledged_input_ = delta.acknowledged_input_;
    result.entities_.reserve(base.entities_.size() + delta.changed_.size());
    for (const EntityState& entity : base.entities_) {
        if (removed.find(entity.id_) != removed.end()) {
            continue;
        }
        const auto change = changed_by_id.find(entity.id_);
        if (change == changed_by_id.end()) {
            result.entities_.push_back(entity);
            continue;
        }
        EntityState updated = entity;
        const EntityDelta& patch = *change->second;
        if ((patch.changed_ & kEntityFieldPosition) != 0U) {
            updated.position_ = patch.position_;
        }
        if ((patch.changed_ & kEntityFieldRotation) != 0U) {
            updated.rotation_ = patch.rotation_;
        }
        if ((patch.changed_ & kEntityFieldScale) != 0U) {
            updated.scale_ = patch.scale_;
        }
        result.entities_.push_back(updated);
    }
    // 基线中不存在、但带全字段的实体是出生
    for (const EntityDelta& entity : delta.changed_) {
        if (base_by_id.find(entity.id_) != base_by_id.end()) {
            continue;
        }
        if (entity.changed_ != kEntityFieldAll) {
            return std::nullopt;
        }
        EntityState spawned;
        spawned.id_ = entity.id_;
        spawned.position_ = entity.position_;
        spawned.rotation_ = entity.rotation_;
        spawned.scale_ = entity.scale_;
        result.entities_.push_back(spawned);
    }
    return result;
}

std::vector<std::byte> encodeSnapshotDelta(const SnapshotDelta& delta) {
    if (delta.changed_.size() > kMaxSnapshotDeltaEntities ||
        delta.removed_.size() > kMaxSnapshotDeltaEntities) {
        throw std::invalid_argument("增量实体数超过上限");
    }
    validateDeltaIds(delta);

    std::size_t size = kDeltaHeaderBytes + delta.removed_.size() * 4U;
    for (const EntityDelta& entity : delta.changed_) {
        size += entityDeltaBytes(entity.changed_);
    }
    if (size > kMaxDatagramBytes) {
        throw std::invalid_argument("增量包超过 UDP 上限");
    }

    std::vector<std::byte> out;
    out.reserve(size);
    writeU32(out, kDeltaMagic);
    writeU16(out, kDeltaVersion);
    writeU16(out, 0);
    writeU32(out, delta.base_tick_);
    writeU32(out, delta.tick_);
    writeU32(out, delta.acknowledged_input_);
    writeU32(out, static_cast<std::uint32_t>(delta.changed_.size()));
    writeU32(out, static_cast<std::uint32_t>(delta.removed_.size()));
    for (const EntityDelta& entity : delta.changed_) {
        writeU32(out, entity.id_);
        writeU8(out, entity.changed_);
        writeU8(out, 0);
        writeU16(out, 0);
        if ((entity.changed_ & kEntityFieldPosition) != 0U) {
            writeVec3(out, entity.position_);
        }
        if ((entity.changed_ & kEntityFieldRotation) != 0U) {
            writeQuat(out, entity.rotation_);
        }
        if ((entity.changed_ & kEntityFieldScale) != 0U) {
            writeVec3(out, entity.scale_);
        }
    }
    for (const std::uint32_t id : delta.removed_) {
        writeU32(out, id);
    }
    return out;
}

std::optional<SnapshotDelta> decodeSnapshotDelta(std::span<const std::byte> data) {
    if (data.size() < kDeltaHeaderBytes || data.size() > kMaxDatagramBytes ||
        readU32(data, 0) != kDeltaMagic || readU16(data, 4) != kDeltaVersion ||
        readU16(data, 6) != 0U) {
        return std::nullopt;
    }
    const std::uint32_t changed_count = readU32(data, 20);
    const std::uint32_t removed_count = readU32(data, 24);
    if (changed_count > kMaxSnapshotDeltaEntities ||
        removed_count > kMaxSnapshotDeltaEntities) {
        return std::nullopt;
    }
    // 先做最小长度检查，避免小包携带大 count 时提前 reserve 大块内存
    const std::uint64_t minimum_bytes =
        kDeltaHeaderBytes + static_cast<std::uint64_t>(changed_count) * 8U +
        static_cast<std::uint64_t>(removed_count) * 4U;
    if (minimum_bytes > data.size()) {
        return std::nullopt;
    }
    SnapshotDelta delta;
    delta.base_tick_ = readU32(data, 8);
    delta.tick_ = readU32(data, 12);
    delta.acknowledged_input_ = readU32(data, 16);
    delta.changed_.reserve(changed_count);
    delta.removed_.reserve(removed_count);

    std::unordered_set<std::uint32_t> ids;
    ids.reserve(static_cast<std::size_t>(changed_count) + removed_count);
    std::size_t offset = kDeltaHeaderBytes;
    for (std::uint32_t i = 0; i < changed_count; ++i) {
        if (offset + 8U > data.size()) {
            return std::nullopt;
        }
        EntityDelta entity;
        entity.id_ = readU32(data, offset);
        entity.changed_ = readU8(data, offset + 4U);
        if (entity.changed_ == 0U || (entity.changed_ & ~kEntityFieldAll) != 0U ||
            readU8(data, offset + 5U) != 0U || readU16(data, offset + 6U) != 0U) {
            return std::nullopt;
        }
        offset += 8U;
        if ((entity.changed_ & kEntityFieldPosition) != 0U) {
            if (offset + 12U > data.size()) {
                return std::nullopt;
            }
            entity.position_ = {readFloat(data, offset), readFloat(data, offset + 4U),
                                readFloat(data, offset + 8U)};
            offset += 12U;
            if (!finiteVec3(entity.position_)) {
                return std::nullopt;
            }
        }
        if ((entity.changed_ & kEntityFieldRotation) != 0U) {
            if (offset + 16U > data.size()) {
                return std::nullopt;
            }
            entity.rotation_ = {readFloat(data, offset), readFloat(data, offset + 4U),
                                readFloat(data, offset + 8U), readFloat(data, offset + 12U)};
            offset += 16U;
            if (!finiteQuat(entity.rotation_)) {
                return std::nullopt;
            }
        }
        if ((entity.changed_ & kEntityFieldScale) != 0U) {
            if (offset + 12U > data.size()) {
                return std::nullopt;
            }
            entity.scale_ = {readFloat(data, offset), readFloat(data, offset + 4U),
                             readFloat(data, offset + 8U)};
            offset += 12U;
            if (!finiteVec3(entity.scale_)) {
                return std::nullopt;
            }
        }
        if (!ids.insert(entity.id_).second) {
            return std::nullopt;
        }
        delta.changed_.push_back(entity);
    }
    for (std::uint32_t i = 0; i < removed_count; ++i) {
        if (offset + 4U > data.size()) {
            return std::nullopt;
        }
        const std::uint32_t id = readU32(data, offset);
        offset += 4U;
        if (!ids.insert(id).second) {
            return std::nullopt;
        }
        delta.removed_.push_back(id);
    }
    if (offset != data.size()) {
        return std::nullopt;
    }
    return delta;
}

} // namespace ow::net
