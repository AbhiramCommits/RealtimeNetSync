#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "netsync/types.hpp"

namespace netsync {

// Deterministic 60 Hz world. Entity ids are 1..256 and map directly to array
// slots (id - 1), which makes snapshot application and delta indexing simple.
class World {
  public:
    static constexpr uint16_t kArenaExtent = 256;
    static constexpr Fixed kMaxSpeed = Fixed::from_int(12);
    static constexpr Fixed kAcceleration = Fixed::from_int(90);

    World();

    void clear();
    EntityId spawn(const Vec3& position);
    EntityId spawn_grid(uint16_t index, uint16_t total);

    EntityState* get(EntityId id);
    const EntityState* get(EntityId id) const;

    uint16_t count() const { return count_; }
    void set_entity_count(uint16_t count);

    std::array<EntityState, kMaxEntities>& entities() { return entities_; }
    const std::array<EntityState, kMaxEntities>& entities() const { return entities_; }

    // Fixed-timestep integration. inputs[i] drives entity slot i (id i+1) and is
    // only applied when inputs[i].tick == t; otherwise the entity coasts.
    void step(Tick t, std::span<const PlayerInput> inputs);

    // FNV-1a 64 over the defined bytes of every live entity.
    uint64_t hash() const;

  private:
    std::array<EntityState, kMaxEntities> entities_{};
    uint16_t count_ = 0;
};

} // namespace netsync
