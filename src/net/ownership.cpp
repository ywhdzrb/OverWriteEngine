// 实体所有权与生命周期事件实现：固定小端编码，解码严格校验。
#include "ow/net/ownership.hpp"

#include <stdexcept>
#include <unordered_set>

namespace ow::net {
namespace {

constexpr std::uint32_t kEventsMagic = 0x4F574556U;  // "OWEV"
constexpr std::uint16_t kEventsVersion = 1U;
constexpr std::size_t kEventHeaderSize = 12U;
constexpr std::size_t kEventSize = 9U;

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

} // namespace

bool OwnershipTable::setOwner(std::uint32_t entity_id, std::uint32_t peer_id) {
    const auto [iterator, inserted] = owners_.try_emplace(entity_id, peer_id);
    if (inserted) {
        return true;
    }
    if (iterator->second == peer_id) {
        return false;
    }
    iterator->second = peer_id;
    return true;
}

std::optional<std::uint32_t> OwnershipTable::ownerOf(std::uint32_t entity_id) const {
    const auto found = owners_.find(entity_id);
    if (found == owners_.end()) {
        return std::nullopt;
    }
    return found->second;
}

bool OwnershipTable::isOwnedBy(std::uint32_t entity_id, std::uint32_t peer_id) const {
    const auto found = owners_.find(entity_id);
    return found != owners_.end() && found->second == peer_id;
}

bool OwnershipTable::canWrite(std::uint32_t entity_id, std::uint32_t peer_id) const {
    if (peer_id == kServerPeer) {
        return true;
    }
    return isOwnedBy(entity_id, peer_id);
}

bool OwnershipTable::removeEntity(std::uint32_t entity_id) {
    return owners_.erase(entity_id) > 0U;
}

std::size_t OwnershipTable::size() const noexcept {
    return owners_.size();
}

bool OwnershipTable::empty() const noexcept {
    return owners_.empty();
}

void OwnershipTable::clear() noexcept {
    owners_.clear();
}

std::vector<EntityEvent> makeEntityEvents(const WorldSnapshot& previous,
                                          const WorldSnapshot& current,
                                          const OwnershipTable& ownership) {
    std::unordered_set<std::uint32_t> previous_ids;
    previous_ids.reserve(previous.entities_.size());
    for (const EntityState& entity : previous.entities_) {
        if (!previous_ids.insert(entity.id_).second) {
            throw std::invalid_argument("前一快照实体 ID 重复");
        }
    }

    std::unordered_set<std::uint32_t> current_ids;
    current_ids.reserve(current.entities_.size());
    std::vector<EntityEvent> events;
    events.reserve(current.entities_.size() + previous.entities_.size());
    for (const EntityState& entity : current.entities_) {
        if (!current_ids.insert(entity.id_).second) {
            throw std::invalid_argument("当前快照实体 ID 重复");
        }
        if (previous_ids.contains(entity.id_)) {
            continue;
        }
        EntityEvent event;
        event.kind_ = EntityEventKind::Spawned;
        event.entity_id_ = entity.id_;
        event.owner_ = ownership.ownerOf(entity.id_).value_or(kServerPeer);
        events.push_back(event);
    }
    for (const EntityState& entity : previous.entities_) {
        if (current_ids.contains(entity.id_)) {
            continue;
        }
        EntityEvent event;
        event.kind_ = EntityEventKind::Destroyed;
        event.entity_id_ = entity.id_;
        event.owner_ = kServerPeer;
        events.push_back(event);
    }
    return events;
}

std::vector<std::byte> encodeEntityEvents(const EntityEventBatch& batch) {
    if (batch.events_.size() > kMaxEntityEvents) {
        throw std::invalid_argument("实体事件数超过上限");
    }
    std::unordered_set<std::uint32_t> ids;
    ids.reserve(batch.events_.size());
    std::vector<std::byte> out;
    out.reserve(kEventHeaderSize + batch.events_.size() * kEventSize);
    writeU32(out, kEventsMagic);
    writeU16(out, kEventsVersion);
    writeU16(out, static_cast<std::uint16_t>(batch.events_.size()));
    writeU32(out, batch.tick_);
    for (const EntityEvent& event : batch.events_) {
        if (!ids.insert(event.entity_id_).second) {
            throw std::invalid_argument("实体事件 ID 重复");
        }
        switch (event.kind_) {
        case EntityEventKind::Spawned:
            break;
        case EntityEventKind::Destroyed:
            if (event.owner_ != kServerPeer) {
                throw std::invalid_argument("销毁事件不应携带 owner");
            }
            break;
        default:
            throw std::invalid_argument("未知实体事件类型");
        }
        out.push_back(static_cast<std::byte>(event.kind_));
        writeU32(out, event.entity_id_);
        writeU32(out, event.owner_);
    }
    return out;
}

std::optional<EntityEventBatch> decodeEntityEvents(std::span<const std::byte> data) {
    if (data.size() < kEventHeaderSize) {
        return std::nullopt;
    }
    if (readU32(data, 0U) != kEventsMagic || readU16(data, 4U) != kEventsVersion) {
        return std::nullopt;
    }
    const std::size_t count = readU16(data, 6U);
    if (count > kMaxEntityEvents) {
        return std::nullopt;
    }
    if (data.size() != kEventHeaderSize + count * kEventSize) {
        return std::nullopt;
    }
    EntityEventBatch batch;
    batch.tick_ = readU32(data, 8U);
    batch.events_.reserve(count);
    std::unordered_set<std::uint32_t> ids;
    ids.reserve(count);
    std::size_t offset = kEventHeaderSize;
    for (std::size_t index = 0; index < count; ++index) {
        const std::uint8_t raw_kind = std::to_integer<std::uint8_t>(data[offset]);
        EntityEvent event;
        if (raw_kind == static_cast<std::uint8_t>(EntityEventKind::Spawned)) {
            event.kind_ = EntityEventKind::Spawned;
        } else if (raw_kind == static_cast<std::uint8_t>(EntityEventKind::Destroyed)) {
            event.kind_ = EntityEventKind::Destroyed;
        } else {
            return std::nullopt;
        }
        event.entity_id_ = readU32(data, offset + 1U);
        event.owner_ = readU32(data, offset + 5U);
        if (event.kind_ == EntityEventKind::Destroyed && event.owner_ != kServerPeer) {
            return std::nullopt;
        }
        if (!ids.insert(event.entity_id_).second) {
            return std::nullopt;
        }
        batch.events_.push_back(event);
        offset += kEventSize;
    }
    return batch;
}

} // namespace ow::net
