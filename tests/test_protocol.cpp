#include "tiny_test.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

#include "netsync/bitstream.hpp"
#include "netsync/protocol.hpp"
#include "netsync/sim.hpp"

using namespace netsync;

namespace {

uint32_t lcg_next(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

World make_random_world(uint16_t entity_count, uint32_t seed) {
    World world;
    for (uint16_t i = 0; i < entity_count; ++i) {
        world.spawn_grid(i, entity_count);
    }
    uint32_t state = seed;
    for (uint16_t i = 0; i < entity_count; ++i) {
        EntityState& e = world.entities()[i];
        e.pos = Vec3(Fixed::from_float(static_cast<float>(lcg_next(state) % 20000) / 100.0f),
                     Fixed::from_float(static_cast<float>(lcg_next(state) % 500) / 100.0f),
                     Fixed::from_float(static_cast<float>(lcg_next(state) % 20000) / 100.0f));
        e.vel = Vec3(Fixed::from_float(static_cast<float>(lcg_next(state) % 1600) / 100.0f - 8.0f),
                     Fixed::from_float(static_cast<float>(lcg_next(state) % 400) / 100.0f - 2.0f),
                     Fixed::from_float(static_cast<float>(lcg_next(state) % 1600) / 100.0f - 8.0f));
        e.yaw_q = static_cast<uint16_t>(lcg_next(state) & 0xFFFFu);
        e.anim = static_cast<uint8_t>(lcg_next(state) & 0x0Fu);
        e.health = static_cast<uint8_t>(50 + lcg_next(state) % 51);
    }
    canonicalize(world);
    return world;
}

} // namespace

TEST_CASE("bitstream round-trips every width from 1 to 32") {
    uint32_t state = 0x12345678u;
    for (int width = 1; width <= 32; ++width) {
        for (int sample = 0; sample < 64; ++sample) {
            const uint32_t mask = width == 32 ? 0xFFFFFFFFu : ((uint32_t(1) << width) - 1u);
            const uint32_t value = lcg_next(state) & mask;
            BitWriter writer;
            writer.write_bits(value, width);
            writer.align();
            BitReader reader(writer.data());
            const uint32_t decoded = reader.read_bits(width);
            CHECK_EQ(decoded, value);
            CHECK(reader.ok());
        }
    }
}

TEST_CASE("bitstream signed values, varints and quantized floats") {
    uint32_t state = 0xABCDEF01u;
    for (int width = 2; width <= 16; ++width) {
        const int32_t limit = (int32_t(1) << (width - 1)) - 1;
        for (int sample = 0; sample < 32; ++sample) {
            const int32_t value =
                static_cast<int32_t>(lcg_next(state) % (static_cast<uint32_t>(limit) * 2u + 1u)) -
                limit;
            BitWriter writer;
            writer.write_signed(value, width);
            writer.align();
            BitReader reader(writer.data());
            CHECK_EQ(reader.read_signed(width), value);
            CHECK(reader.ok());
        }
    }

    const uint64_t varints[] = {
        0, 1, 127, 128, 300, 65535, 16777216, 0xFFFFFFFFULL, 0x123456789ABCDEFULL};
    for (uint64_t value : varints) {
        BitWriter writer;
        writer.write_varint(value);
        writer.align();
        BitReader reader(writer.data());
        CHECK_EQ(reader.read_varint(), value);
        CHECK(reader.ok());
    }

    for (int sample = 0; sample < 100; ++sample) {
        const float value = static_cast<float>(sample) * 7.25f;
        BitWriter writer;
        writer.write_float(value, 0.0f, 1000.0f, 12);
        writer.align();
        BitReader reader(writer.data());
        CHECK_NEAR(reader.read_float(0.0f, 1000.0f, 12), value, 0.25);
    }

    BitWriter writer;
    writer.write_bits(0xFFFFFFFFu, 32);
    writer.align();
    CHECK_EQ(writer.bits_written(), 32u);
    CHECK_EQ(writer.bytes_written(), 4u);
}

TEST_CASE("packet header round-trip") {
    const PacketHeader headers[] = {
        {PacketType::Hello, 0, 0, 0},
        {PacketType::SnapshotDelta, 65535, 65534, 0xDEADBEEFu},
        {PacketType::Event, 1, 65535, 0x80000000u},
    };
    for (const auto& header : headers) {
        BitWriter writer;
        write_packet_header(writer, header);
        writer.align();
        CHECK_EQ(writer.bytes_written(), 10u);
        BitReader reader(writer.data());
        PacketHeader decoded;
        CHECK(read_packet_header(reader, decoded));
        CHECK_EQ(static_cast<int>(decoded.type), static_cast<int>(header.type));
        CHECK_EQ(decoded.sequence, header.sequence);
        CHECK_EQ(decoded.ack, header.ack);
        CHECK_EQ(decoded.ack_bitfield, header.ack_bitfield);
    }

    BitWriter bad;
    bad.write_bits(0x00, 8);
    bad.write_bits(0, 67);
    bad.align();
    BitReader reader(bad.data());
    PacketHeader decoded;
    CHECK(!read_packet_header(reader, decoded));
    CHECK(reader.error());
}

TEST_CASE("every protocol message round-trips") {
    {
        const ClientHello message{0xCAFEBABEu, 60, kProtocolVersion};
        BitWriter writer;
        write_client_hello(writer, message);
        BitReader reader(writer.data());
        ClientHello decoded;
        CHECK(read_client_hello(reader, decoded));
        CHECK_EQ(decoded.nonce, message.nonce);
        CHECK_EQ(decoded.tick_rate, message.tick_rate);
        CHECK_EQ(decoded.version, message.version);
    }
    {
        const ServerWelcome message{42, 60, 123456, 0x11223344u};
        BitWriter writer;
        write_server_welcome(writer, message);
        BitReader reader(writer.data());
        ServerWelcome decoded;
        CHECK(read_server_welcome(reader, decoded));
        CHECK_EQ(decoded.entity_id, message.entity_id);
        CHECK_EQ(decoded.server_tick, message.server_tick);
        CHECK_EQ(decoded.nonce, message.nonce);
    }
    {
        InputFrame message;
        message.count = 8;
        uint32_t state = 77;
        for (auto& input : message.inputs) {
            input.tick = lcg_next(state);
            input.buttons = static_cast<uint8_t>(lcg_next(state) & 0xFFu);
            input.move_x = static_cast<int8_t>(lcg_next(state) & 0xFFu);
            input.move_y = static_cast<int8_t>(lcg_next(state) & 0xFFu);
            input.yaw_q = static_cast<uint16_t>(lcg_next(state) & 0xFFFFu);
        }
        BitWriter writer;
        write_input_frame(writer, message);
        BitReader reader(writer.data());
        InputFrame decoded;
        CHECK(read_input_frame(reader, decoded));
        CHECK_EQ(decoded.count, message.count);
        for (int i = 0; i < 8; ++i) {
            CHECK_EQ(decoded.inputs[i].tick, message.inputs[i].tick);
            CHECK_EQ(decoded.inputs[i].move_x, message.inputs[i].move_x);
            CHECK_EQ(decoded.inputs[i].move_y, message.inputs[i].move_y);
            CHECK_EQ(decoded.inputs[i].yaw_q, message.inputs[i].yaw_q);
        }
    }
    {
        const AckSnapshot message{999, 0x0123456789ABCDEFULL};
        BitWriter writer;
        write_ack_snapshot(writer, message);
        BitReader reader(writer.data());
        AckSnapshot decoded;
        CHECK(read_ack_snapshot(reader, decoded));
        CHECK_EQ(decoded.tick, message.tick);
        CHECK_EQ(decoded.world_hash, message.world_hash);
    }
    {
        for (int subtype = 0; subtype <= 1; ++subtype) {
            ControlMessage message;
            message.subtype = static_cast<ControlSubtype>(subtype);
            message.last_tick = 4242;
            message.reason = 3;
            BitWriter writer;
            write_control(writer, message);
            BitReader reader(writer.data());
            ControlMessage decoded;
            CHECK(read_control(reader, decoded));
            CHECK_EQ(static_cast<int>(decoded.subtype), subtype);
            if (subtype == 0) {
                CHECK_EQ(decoded.last_tick, message.last_tick);
            }
            CHECK_EQ(decoded.reason, message.reason);
        }
    }
    {
        const EventMessage message{7, 2, "player joined the arena"};
        BitWriter writer;
        write_event(writer, message);
        BitReader reader(writer.data());
        EventMessage decoded;
        CHECK(read_event(reader, decoded));
        CHECK_EQ(decoded.event_id, message.event_id);
        CHECK_EQ(decoded.channel, message.channel);
        CHECK_EQ(decoded.text, message.text);
    }
    {
        World world = make_random_world(32, 5);
        BitWriter writer;
        write_snapshot_full(world, 777, writer);
        writer.align();
        BitReader reader(writer.data());
        World decoded;
        Tick tick = 0;
        CHECK(read_snapshot_full(reader, decoded, &tick));
        CHECK_EQ(tick, 777u);
        CHECK_EQ(decoded.hash(), world.hash());
    }
    {
        World baseline = make_random_world(32, 6);
        World current = baseline;
        for (uint16_t i = 0; i < current.count(); i += 3) {
            current.entities()[i].pos.x += Fixed::from_float(1.25f);
            current.entities()[i].vel.z += Fixed::from_float(0.5f);
            current.entities()[i].yaw_q += 4096;
        }
        canonicalize(current);
        BitWriter writer;
        write_snapshot_delta(baseline, current, 100, 101, writer);
        writer.align();
        BitReader reader(writer.data());
        World applied = baseline;
        CHECK(read_snapshot_delta(reader, applied));
        CHECK_EQ(applied.hash(), current.hash());
    }
}

TEST_CASE("delta of an unchanged world fits a small budget") {
    World world = make_random_world(64, 1);
    const std::vector<uint8_t> delta = serialize_snapshot_delta(world, world, 500, 501);
    std::cout << "    unchanged 64-entity delta: " << delta.size() << " bytes\n";
    CHECK(delta.size() <= 16u);
    BitReader reader(delta);
    World applied = world;
    CHECK(read_snapshot_delta(reader, applied));
    CHECK_EQ(applied.hash(), world.hash());
}

TEST_CASE("delta apply reproduces the source hash and beats a full snapshot") {
    World baseline = make_random_world(64, 0xBEEF);
    World current = baseline;
    // 10% of the 64 entities move.
    for (uint16_t i = 0; i < 64; i += 10) {
        EntityState& e = current.entities()[i];
        e.pos.x += Fixed::from_float(0.75f);
        e.pos.z -= Fixed::from_float(0.5f);
        e.vel.x += Fixed::from_float(1.0f);
        e.yaw_q = static_cast<uint16_t>(e.yaw_q + 1024);
        e.anim = static_cast<uint8_t>(e.anim + 1);
    }
    canonicalize(current);

    const std::vector<uint8_t> full = serialize_snapshot_full(current, 900);
    const std::vector<uint8_t> delta = serialize_snapshot_delta(baseline, current, 899, 900);
    std::cout << "    64 entities, 10% moving: full=" << full.size()
              << " bytes delta=" << delta.size() << " bytes"
              << " compression=" << (double(full.size()) / double(delta.size())) << "x\n";
    CHECK(delta.size() < full.size() / 4);

    World from_full;
    BitReader full_reader(full);
    CHECK(read_snapshot_full(full_reader, from_full));
    CHECK_EQ(from_full.hash(), current.hash());

    World from_delta = baseline;
    BitReader delta_reader(delta);
    CHECK(read_snapshot_delta(delta_reader, from_delta));
    CHECK_EQ(from_delta.hash(), current.hash());
}

TEST_CASE("truncated and corrupt buffers are rejected without crashing") {
    World world = make_random_world(8, 9);
    const std::vector<uint8_t> full = serialize_snapshot_full(world, 42);
    for (size_t length = 0; length < full.size(); ++length) {
        BitReader reader(full.data(), length);
        World decoded;
        CHECK(!read_snapshot_full(reader, decoded));
        CHECK(reader.error());
    }

    {
        std::vector<uint8_t> corrupt = full;
        corrupt[0] ^= 0xFFu;
        BitWriter writer;
        writer.write_bits(0, 8);
        writer.align();
        BitReader reader(corrupt);
        PacketHeader header;
        CHECK(!read_packet_header(reader, header));
    }

    {
        BitWriter writer;
        writer.write_bits(10, 32);
        writer.write_bits(11, 32);
        writer.write_varint(300);
        writer.align();
        World baseline = world;
        BitReader reader(writer.data());
        CHECK(!read_snapshot_delta(reader, baseline));
    }

    for (int trial = 0; trial < 100; ++trial) {
        uint32_t state = static_cast<uint32_t>(trial) * 2654435761u + 1u;
        const size_t length = lcg_next(state) % 64;
        std::vector<uint8_t> garbage(length);
        for (auto& byte : garbage) {
            byte = static_cast<uint8_t>(lcg_next(state));
        }
        BitReader reader(garbage);
        PacketHeader header;
        const bool ok = read_packet_header(reader, header);
        if (!ok) {
            CHECK(reader.error());
        }
    }
}

TINY_TEST_MAIN()
