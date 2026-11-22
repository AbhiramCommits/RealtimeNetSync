#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>

#include "netsync/sim.hpp"

namespace netsync {

struct SnapshotEntry {
    Tick tick = 0;
    uint64_t received_us = 0;
    World world;
};

// Time-ordered history of authoritative snapshots used for remote entity
// latency compensation. Sampling is tick-based: the caller supplies the server
// tick it wants to render, and the buffer interpolates between bracketing
// snapshots or extrapolates (for a capped number of ticks) past the newest one.
class SnapshotBuffer {
  public:
    explicit SnapshotBuffer(size_t capacity = 128);

    void clear();
    void add(Tick tick, const World& world, uint64_t received_us);

    bool empty() const { return entries_.empty(); }
    size_t size() const { return entries_.size(); }
    Tick newest_tick() const { return entries_.empty() ? 0 : entries_.back().tick; }
    Tick oldest_tick() const { return entries_.empty() ? 0 : entries_.front().tick; }
    uint64_t newest_received_us() const {
        return entries_.empty() ? 0 : entries_.back().received_us;
    }

    const World* find(Tick tick) const;
    const World& latest() const { return entries_.back().world; }

    // `target_tick` may be fractional. `max_extrapolation_ticks == 0` freezes at
    // the newest snapshot instead of extrapolating.
    World sample(double target_tick, uint32_t max_extrapolation_ticks) const;

    static World blend(const World& older, const World& newer, Fixed alpha);

  private:
    std::deque<SnapshotEntry> entries_;
    size_t capacity_;
};

} // namespace netsync
