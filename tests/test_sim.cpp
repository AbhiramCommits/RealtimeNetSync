#include "tiny_test.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

#include "netsync/fixed.hpp"
#include "netsync/sim.hpp"

using namespace netsync;

namespace {

uint32_t lcg_next(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

struct DeterminismResult {
    uint64_t hash = 0;
    bool bounds_ok = true;
};

DeterminismResult run_replay(uint32_t seed) {
    DeterminismResult result;
    World world;
    for (uint16_t i = 0; i < 64; ++i) {
        world.spawn_grid(i, 64);
    }

    uint32_t state = seed;
    std::vector<PlayerInput> inputs(64);
    for (Tick tick = 1; tick <= 10000; ++tick) {
        for (auto& input : inputs) {
            input.tick = tick;
            input.buttons = static_cast<uint8_t>(lcg_next(state) & 0x07u);
            input.move_x = static_cast<int8_t>(static_cast<int>(lcg_next(state) % 5u) - 2);
            input.move_y = static_cast<int8_t>(static_cast<int>(lcg_next(state) % 5u) - 2);
            input.yaw_q = static_cast<uint16_t>(lcg_next(state) & 0xFFFFu);
        }
        world.step(tick, inputs);
        for (const auto& entity : world.entities()) {
            if (entity.id == 0) {
                continue;
            }
            if (entity.pos.x < Fixed(0) || entity.pos.x > Fixed::from_int(256) ||
                entity.pos.z < Fixed(0) || entity.pos.z > Fixed::from_int(256) ||
                entity.pos.y < Fixed(0) || entity.pos.y > Fixed::from_int(256)) {
                result.bounds_ok = false;
            }
        }
    }
    result.hash = world.hash();
    return result;
}

} // namespace

TEST_CASE("fixed-point arithmetic identities") {
    const Fixed a = Fixed::from_float(1.5f);
    const Fixed b = Fixed::from_float(2.25f);
    CHECK_NEAR(a.to_float(), 1.5, 1e-6);
    CHECK_NEAR(b.to_float(), 2.25, 1e-6);
    CHECK_EQ((a + b).raw(), Fixed::from_float(3.75f).raw());
    CHECK_EQ((b - a).raw(), Fixed::from_float(0.75f).raw());
    CHECK_NEAR((a * b).to_float(), 3.375, 1e-6);
    CHECK_NEAR((b / a).to_float(), 1.5, 1e-6);
    CHECK_EQ(Fixed::from_int(0).raw(), 0);
    CHECK_EQ((-a).to_float(), -1.5f);
    CHECK_EQ(Fixed::from_int(3) + Fixed::from_int(4), Fixed::from_int(7));
    CHECK_EQ(Fixed::from_int(3) - Fixed::from_int(4), Fixed::from_int(-1));

    const Fixed sqrt4 = Fixed::sqrt(Fixed::from_int(4));
    CHECK_NEAR(sqrt4.to_float(), 2.0, 1e-4);
    const Fixed sqrt2 = Fixed::sqrt(Fixed::from_int(2));
    CHECK_NEAR(sqrt2.to_float(), 1.41421356, 1e-4);

    const Vec3 v = Vec3::from_int(3, 4, 0);
    CHECK_EQ(v.length_sq(), Fixed::from_int(25));
    CHECK_EQ((v + Vec3::from_int(1, -1, 2)), Vec3::from_int(4, 3, 2));
    CHECK_EQ(v.scale(Fixed::from_int(2)), Vec3::from_int(6, 8, 0));

    // Division by zero is defined as zero instead of undefined behaviour.
    CHECK_EQ((a / Fixed(0)).raw(), 0);
}

TEST_CASE("determinism across 10000 ticks with 64 entities") {
    const DeterminismResult first = run_replay(0xC0FFEEu);
    const DeterminismResult second = run_replay(0xC0FFEEu);
    CHECK(first.bounds_ok);
    CHECK(second.bounds_ok);
    CHECK_NE(first.hash, 0u);
    CHECK_EQ(first.hash, second.hash);
    std::cout << "    determinism hash: 0x" << std::hex << first.hash << std::dec << "\n";
}

TEST_CASE("entities never leave the arena") {
    World world;
    for (uint16_t i = 0; i < 64; ++i) {
        world.spawn_grid(i, 64);
    }
    uint32_t state = 991;
    std::vector<PlayerInput> inputs(64);
    for (Tick tick = 1; tick <= 2000; ++tick) {
        for (auto& input : inputs) {
            input.tick = tick;
            input.buttons = 0;
            input.move_x = static_cast<int8_t>(static_cast<int>(lcg_next(state) % 3u) - 1);
            input.move_y = static_cast<int8_t>(static_cast<int>(lcg_next(state) % 3u) - 1);
            input.yaw_q = 0;
        }
        world.step(tick, inputs);
        for (const auto& entity : world.entities()) {
            if (entity.id == 0) {
                continue;
            }
            CHECK(entity.pos.x >= Fixed(0));
            CHECK(entity.pos.x <= Fixed::from_int(256));
            CHECK(entity.pos.z >= Fixed(0));
            CHECK(entity.pos.z <= Fixed::from_int(256));
            CHECK(entity.pos.y >= Fixed(0));
            CHECK(entity.pos.y <= Fixed::from_int(256));
        }
    }
}

TINY_TEST_MAIN()
