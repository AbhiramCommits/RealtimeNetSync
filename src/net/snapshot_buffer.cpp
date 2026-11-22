#include "netsync/snapshot_buffer.hpp"

#include <algorithm>
#include <cmath>

namespace netsync {
namespace {

constexpr int32_t kTickUnitsRaw = 1092; // 1/60 s in 16.16

double tick_distance(Tick a, Tick b) { return static_cast<double>(static_cast<int32_t>(a - b)); }

uint16_t blend_yaw(uint16_t a, uint16_t b, float alpha) {
    const int16_t shortest = static_cast<int16_t>(b - a);
    const int32_t blended = static_cast<int32_t>(a) + static_cast<int32_t>(shortest * alpha);
    return static_cast<uint16_t>(blended & 0xFFFF);
}

} // namespace

SnapshotBuffer::SnapshotBuffer(size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

void SnapshotBuffer::clear() { entries_.clear(); }

void SnapshotBuffer::add(Tick tick, const World& world, uint64_t received_us) {
    if (!entries_.empty()) {
        const int32_t delta = static_cast<int32_t>(tick - entries_.back().tick);
        if (delta == 0) {
            entries_.back().world = world;
            entries_.back().received_us = received_us;
            return;
        }
        if (delta > 0) {
            entries_.push_back(SnapshotEntry{tick, received_us, world});
        } else {
            // Out-of-order snapshot: insert it in tick order.
            auto it = entries_.begin();
            while (it != entries_.end() && static_cast<int32_t>(it->tick - tick) < 0) {
                ++it;
            }
            if (it != entries_.end() && it->tick == tick) {
                it->world = world;
                it->received_us = received_us;
            } else {
                entries_.insert(it, SnapshotEntry{tick, received_us, world});
            }
        }
    } else {
        entries_.push_back(SnapshotEntry{tick, received_us, world});
    }
    while (entries_.size() > capacity_) {
        entries_.pop_front();
    }
}

const World* SnapshotBuffer::find(Tick tick) const {
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        if (it->tick == tick) {
            return &it->world;
        }
    }
    return nullptr;
}

World SnapshotBuffer::blend(const World& older, const World& newer, Fixed alpha) {
    World result = older;
    const uint16_t count = std::max(older.count(), newer.count());
    result.set_entity_count(count);
    for (uint16_t i = 0; i < count; ++i) {
        EntityState& out = result.entities()[i];
        const EntityState& a = older.entities()[i];
        const EntityState& b = newer.entities()[i];
        if (b.id == 0) {
            out = a;
            continue;
        }
        if (a.id == 0) {
            out = b;
            continue;
        }
        out = a;
        out.pos = a.pos + (b.pos - a.pos) * alpha;
        out.vel = a.vel + (b.vel - a.vel) * alpha;
        out.yaw_q = blend_yaw(a.yaw_q, b.yaw_q, alpha.to_float());
        if (alpha > Fixed::from_raw(32768)) {
            out.anim = b.anim;
            out.health = b.health;
        }
    }
    return result;
}

World SnapshotBuffer::sample(double target_tick, uint32_t max_extrapolation_ticks) const {
    if (entries_.empty()) {
        return World{};
    }
    if (target_tick <= static_cast<double>(entries_.front().tick)) {
        return entries_.front().world;
    }
    if (target_tick >= static_cast<double>(entries_.back().tick)) {
        const double ahead = target_tick - static_cast<double>(entries_.back().tick);
        const double capped = std::min<double>(ahead, static_cast<double>(max_extrapolation_ticks));
        if (capped <= 0.0) {
            return entries_.back().world;
        }
        World result = entries_.back().world;
        const Fixed dt = Fixed::from_raw(static_cast<int32_t>(capped * kTickUnitsRaw));
        for (uint16_t i = 0; i < result.count(); ++i) {
            EntityState& e = result.entities()[i];
            e.pos += e.vel * dt;
            e.pos.x = Fixed::clamp(e.pos.x, Fixed(0), Fixed::from_int(World::kArenaExtent));
            e.pos.z = Fixed::clamp(e.pos.z, Fixed(0), Fixed::from_int(World::kArenaExtent));
        }
        return result;
    }

    for (size_t i = 1; i < entries_.size(); ++i) {
        const SnapshotEntry& b = entries_[i];
        const SnapshotEntry& a = entries_[i - 1];
        if (target_tick >= static_cast<double>(a.tick) &&
            target_tick <= static_cast<double>(b.tick)) {
            const double span = tick_distance(b.tick, a.tick);
            const double offset = target_tick - static_cast<double>(a.tick);
            const float alpha = span > 0.0 ? static_cast<float>(offset / span) : 0.0f;
            return blend(a.world, b.world, Fixed::from_float(alpha));
        }
    }
    return entries_.back().world;
}

} // namespace netsync
