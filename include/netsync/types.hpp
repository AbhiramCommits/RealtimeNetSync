#pragma once

#include <cstdint>

#include "netsync/fixed.hpp"

namespace netsync {

using EntityId = uint16_t;
using Tick = uint32_t;

constexpr uint16_t kMaxEntities = 256;
constexpr uint16_t kTickRate = 60;
constexpr uint32_t kTickIntervalUs = 16667; // 60 Hz, rounded to the nearest microsecond

struct PlayerInput {
    Tick tick = 0;
    uint8_t buttons = 0;
    int8_t move_x = 0;
    int8_t move_y = 0;
    uint16_t yaw_q = 0;
};

struct EntityState {
    EntityId id = 0;
    Vec3 pos;
    Vec3 vel;
    uint16_t yaw_q = 0;
    uint8_t anim = 0;
    uint8_t health = 0;
};

inline constexpr uint8_t kButtonJump = 1u << 0;
inline constexpr uint8_t kButtonFire = 1u << 1;
inline constexpr uint8_t kButtonSprint = 1u << 2;

} // namespace netsync
