#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "netsync/bitstream.hpp"
#include "netsync/sim.hpp"
#include "netsync/types.hpp"

namespace netsync {

// Packet type (3 bits):
//   0 Hello          1 Welcome        2 InputFrame     3 SnapshotFull
//   4 SnapshotDelta  5 AckSnapshot    6 Control        7 EventMessage
//
// Control carries a 2-bit subtype (0 ResyncRequest, 1 Disconnect).
enum class PacketType : uint8_t {
    Hello = 0,
    Welcome = 1,
    InputFrame = 2,
    SnapshotFull = 3,
    SnapshotDelta = 4,
    AckSnapshot = 5,
    Control = 6,
    Event = 7,
};

enum class ControlSubtype : uint8_t {
    ResyncRequest = 0,
    Disconnect = 1,
};

// Bit-packed packet header (75 bits, zero-padded to 10 bytes before payload):
//   field          width
//   magic            8   (0x4E 'N')
//   packet type      3
//   sequence        16
//   ack             16
//   ack bitfield    32
//   -------------------
//   total           75
struct PacketHeader {
    PacketType type = PacketType::Hello;
    uint16_t sequence = 0;
    uint16_t ack = 0;
    uint32_t ack_bitfield = 0;
};

inline constexpr uint8_t kProtocolMagic = 0x4E;
inline constexpr uint8_t kProtocolVersion = 1;
inline constexpr int kMaxInputsPerFrame = 8;

// Snapshot field mask (6 bits):
//   bit 0 position (3 x 16 bits)   bit 1 velocity (3 x 12 bits)
//   bit 2 yaw (9 bits)             bit 3 anim (8 bits)
//   bit 4 health (8 bits)          bit 5 entity id (16 bits, new entity)
enum SnapshotField : uint8_t {
    kFieldPosition = 1u << 0,
    kFieldVelocity = 1u << 1,
    kFieldYaw = 1u << 2,
    kFieldAnim = 1u << 3,
    kFieldHealth = 1u << 4,
    kFieldId = 1u << 5,
};

void write_packet_header(BitWriter& writer, const PacketHeader& header);
bool read_packet_header(BitReader& reader, PacketHeader& header);

struct ClientHello {
    uint32_t nonce = 0;
    uint16_t tick_rate = kTickRate;
    uint8_t version = kProtocolVersion;
};

struct ServerWelcome {
    EntityId entity_id = 0;
    uint16_t tick_rate = kTickRate;
    Tick server_tick = 0;
    uint32_t nonce = 0;
};

struct InputFrame {
    uint8_t count = 0;
    std::array<PlayerInput, kMaxInputsPerFrame> inputs{};
};

struct AckSnapshot {
    Tick tick = 0;
    uint64_t world_hash = 0;
};

struct ControlMessage {
    ControlSubtype subtype = ControlSubtype::ResyncRequest;
    Tick last_tick = 0;
    uint8_t reason = 0;
};

struct EventMessage {
    uint32_t event_id = 0;
    uint8_t channel = 0;
    std::string text;
};

void write_client_hello(BitWriter& writer, const ClientHello& message);
bool read_client_hello(BitReader& reader, ClientHello& message);

void write_server_welcome(BitWriter& writer, const ServerWelcome& message);
bool read_server_welcome(BitReader& reader, ServerWelcome& message);

void write_input_frame(BitWriter& writer, const InputFrame& message);
bool read_input_frame(BitReader& reader, InputFrame& message);

void write_ack_snapshot(BitWriter& writer, const AckSnapshot& message);
bool read_ack_snapshot(BitReader& reader, AckSnapshot& message);

void write_control(BitWriter& writer, const ControlMessage& message);
bool read_control(BitReader& reader, ControlMessage& message);

void write_event(BitWriter& writer, const EventMessage& message);
bool read_event(BitReader& reader, EventMessage& message);

// --- Quantization -----------------------------------------------------------
// Positions: 16 bits over [0, 256] units. Velocity: 12 bits over [-16, 16]
// units/s. Yaw: 9 bits over the full 16-bit yaw range.
inline constexpr Fixed kArenaMin = Fixed::from_int(0);
inline constexpr Fixed kArenaMax = Fixed::from_int(World::kArenaExtent);
inline constexpr Fixed kVelocityMin = Fixed::from_int(-16);
inline constexpr Fixed kVelocityMax = Fixed::from_int(16);

uint16_t quantize_position(Fixed value);
Fixed dequantize_position(uint16_t value);
uint16_t quantize_velocity(Fixed value);
Fixed dequantize_velocity(uint16_t value);
uint16_t quantize_yaw(uint16_t yaw);
uint16_t dequantize_yaw(uint16_t yaw);

// Snap every entity onto the wire grid. The server applies this after each
// simulation tick so that a full snapshot reproduces the authoritative world
// bit-for-bit on the client.
void canonicalize(World& world);

void write_snapshot_full(const World& world, Tick tick, BitWriter& writer);
bool read_snapshot_full(BitReader& reader, World& world, Tick* tick_out = nullptr);

// `fidelity_stride` > 1 omits changed entities whose slot is not a multiple of
// the stride. Each client always accepts deltas against its last acked
// baseline, so omitted entities are simply refreshed on a later tick.
void write_snapshot_delta(const World& baseline, const World& current, Tick baseline_tick,
                          Tick tick, BitWriter& writer, uint8_t fidelity_stride = 1);
bool read_snapshot_delta(BitReader& reader, World& baseline_in_out,
                         Tick* baseline_tick_out = nullptr, Tick* tick_out = nullptr);

std::vector<uint8_t> serialize_snapshot_full(const World& world, Tick tick);
std::vector<uint8_t> serialize_snapshot_delta(const World& baseline, const World& current,
                                              Tick baseline_tick, Tick tick,
                                              uint8_t fidelity_stride = 1);

} // namespace netsync
