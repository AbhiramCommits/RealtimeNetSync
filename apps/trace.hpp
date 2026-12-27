#pragma once

#include <cstdint>
#include <fstream>
#include <vector>

#include "netsync/sim.hpp"

// Binary position trace, compared offline by scripts/real_udp.py. Each record is
// a row of little-endian int32 values: tick, local entity id (0 for the server),
// entity count, then raw 16.16 x/y/z for every entity in id order.
inline constexpr int32_t kNoPosition = INT32_MIN;

inline void write_trace(std::ofstream& out, netsync::Tick tick, netsync::EntityId local_id,
                        const netsync::World& world, const netsync::EntityState* local = nullptr) {
    const uint16_t count = static_cast<uint16_t>(world.count());
    std::vector<int32_t> row{static_cast<int32_t>(tick), local_id, count};
    for (uint16_t id = 1; id <= count; ++id) {
        const netsync::EntityState* entity = id == local_id ? local : world.get(id);
        if (entity == nullptr) {
            row.insert(row.end(), 3, kNoPosition);
        } else {
            row.insert(row.end(), {entity->pos.x.raw(), entity->pos.y.raw(), entity->pos.z.raw()});
        }
    }
    out.write(reinterpret_cast<const char*>(row.data()),
              static_cast<std::streamsize>(row.size() * sizeof(int32_t)));
}
