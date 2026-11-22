#include "netsync/sim.hpp"

#include <algorithm>
#include <cmath>

namespace netsync {
namespace {

constexpr Fixed kFixedDt = Fixed::from_raw(1092);      // 1/60 s in 16.16
constexpr Fixed kDrag = Fixed::from_raw(64225);        // 0.98
constexpr Fixed kRestitution = Fixed::from_raw(32768); // 0.5

void hash_u32(uint64_t& h, uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        h ^= static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
        h *= 1099511628211ULL;
    }
}

void hash_u16(uint64_t& h, uint16_t value) {
    for (int i = 0; i < 2; ++i) {
        h ^= static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
        h *= 1099511628211ULL;
    }
}

void hash_u8(uint64_t& h, uint8_t value) {
    h ^= value;
    h *= 1099511628211ULL;
}

} // namespace

World::World() { clear(); }

void World::clear() {
    entities_.fill(EntityState{});
    count_ = 0;
}

EntityId World::spawn(const Vec3& position) {
    if (count_ >= kMaxEntities) {
        return 0;
    }
    ++count_;
    EntityId id = count_;
    EntityState& e = entities_[id - 1];
    e = EntityState{};
    e.id = id;
    e.pos = position;
    e.vel = Vec3{};
    e.yaw_q = 0;
    e.anim = 0;
    e.health = 100;
    return id;
}

EntityId World::spawn_grid(uint16_t index, uint16_t total) {
    const uint16_t cols = static_cast<uint16_t>(std::ceil(std::sqrt(static_cast<double>(total))));
    if (cols == 0) {
        return 0;
    }
    const int32_t spacing = 24;
    const int32_t offset_x = 40;
    const int32_t offset_z = 40;
    int32_t col = index % cols;
    int32_t row = index / cols;
    int32_t x = offset_x + col * spacing;
    int32_t z = offset_z + row * spacing;
    return spawn(Vec3::from_int(x, 0, z));
}

EntityState* World::get(EntityId id) {
    if (id == 0 || id > count_) {
        return nullptr;
    }
    return &entities_[id - 1];
}

const EntityState* World::get(EntityId id) const {
    if (id == 0 || id > count_) {
        return nullptr;
    }
    return &entities_[id - 1];
}

void World::set_entity_count(uint16_t count) { count_ = std::min<uint16_t>(count, kMaxEntities); }

void World::step(Tick t, std::span<const PlayerInput> inputs) {
    const Fixed extent = Fixed::from_int(kArenaExtent);
    const Fixed max_speed_sq = kMaxSpeed * kMaxSpeed;

    for (uint16_t i = 0; i < count_; ++i) {
        EntityState& e = entities_[i];
        const PlayerInput* input = i < inputs.size() ? &inputs[i] : nullptr;
        const bool has_input = input != nullptr && input->tick == t;

        Fixed ax = Fixed(0);
        Fixed az = Fixed(0);
        if (has_input) {
            ax = Fixed::from_int(input->move_x) * kAcceleration;
            az = Fixed::from_int(input->move_y) * kAcceleration;
            e.yaw_q = input->yaw_q;
            e.anim = input->buttons;
        }

        e.vel.x += ax * kFixedDt;
        e.vel.z += az * kFixedDt;

        Fixed speed_sq = e.vel.length_sq();
        if (speed_sq > max_speed_sq) {
            Fixed speed = Fixed::sqrt(speed_sq);
            if (speed.raw() > 0) {
                e.vel = e.vel.scale(kMaxSpeed / speed);
            }
        }

        e.pos += e.vel * kFixedDt;

        // Bounce off the 256 x 256 arena walls. Reflect around the wall and
        // clamp so a point entity can never be outside [0, extent].
        if (e.pos.x < Fixed(0)) {
            e.pos.x = Fixed(0) - e.pos.x;
            e.vel.x = Fixed(0) - e.vel.x * kRestitution;
        } else if (e.pos.x > extent) {
            e.pos.x = extent - (e.pos.x - extent);
            e.vel.x = Fixed(0) - e.vel.x * kRestitution;
        }
        if (e.pos.z < Fixed(0)) {
            e.pos.z = Fixed(0) - e.pos.z;
            e.vel.z = Fixed(0) - e.vel.z * kRestitution;
        } else if (e.pos.z > extent) {
            e.pos.z = extent - (e.pos.z - extent);
            e.vel.z = Fixed(0) - e.vel.z * kRestitution;
        }
        if (e.pos.y < Fixed(0)) {
            e.pos.y = Fixed(0);
            e.vel.y = Fixed(0);
        } else if (e.pos.y > extent) {
            e.pos.y = extent;
            e.vel.y = Fixed(0);
        }
        e.pos.x = Fixed::clamp(e.pos.x, Fixed(0), extent);
        e.pos.z = Fixed::clamp(e.pos.z, Fixed(0), extent);

        e.vel = e.vel.scale(kDrag);
        if (e.vel.length_sq() < Fixed::from_raw(1)) {
            e.vel = Vec3{};
        }
        if (e.health == 0) {
            e.anim = 0;
        }
    }
}

uint64_t World::hash() const {
    uint64_t h = 1469598103934665603ULL;
    hash_u16(h, count_);
    for (uint16_t i = 0; i < count_; ++i) {
        const EntityState& e = entities_[i];
        hash_u16(h, e.id);
        hash_u32(h, static_cast<uint32_t>(e.pos.x.raw()));
        hash_u32(h, static_cast<uint32_t>(e.pos.y.raw()));
        hash_u32(h, static_cast<uint32_t>(e.pos.z.raw()));
        hash_u32(h, static_cast<uint32_t>(e.vel.x.raw()));
        hash_u32(h, static_cast<uint32_t>(e.vel.y.raw()));
        hash_u32(h, static_cast<uint32_t>(e.vel.z.raw()));
        hash_u16(h, e.yaw_q);
        hash_u8(h, e.anim);
        hash_u8(h, e.health);
    }
    return h;
}

} // namespace netsync
