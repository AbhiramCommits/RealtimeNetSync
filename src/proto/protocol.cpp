#include "netsync/protocol.hpp"

#include <algorithm>
#include <cstddef>

namespace netsync {

void write_packet_header(BitWriter& writer, const PacketHeader& header) {
    writer.write_bits(kProtocolMagic, 8);
    writer.write_bits(static_cast<uint32_t>(header.type), 3);
    writer.write_bits(header.sequence, 16);
    writer.write_bits(header.ack, 16);
    writer.write_bits(header.ack_bitfield, 32);
}

bool read_packet_header(BitReader& reader, PacketHeader& header) {
    const uint32_t magic = reader.read_bits(8);
    if (!reader.ok() || magic != kProtocolMagic) {
        reader.set_error();
        return false;
    }
    const uint32_t type = reader.read_bits(3);
    header.type = static_cast<PacketType>(type);
    header.sequence = static_cast<uint16_t>(reader.read_bits(16));
    header.ack = static_cast<uint16_t>(reader.read_bits(16));
    header.ack_bitfield = reader.read_bits(32);
    return reader.ok();
}

void write_client_hello(BitWriter& writer, const ClientHello& message) {
    writer.write_bits(message.version, 8);
    writer.write_bits(message.tick_rate, 16);
    writer.write_bits(message.nonce, 32);
}

bool read_client_hello(BitReader& reader, ClientHello& message) {
    message.version = static_cast<uint8_t>(reader.read_bits(8));
    message.tick_rate = static_cast<uint16_t>(reader.read_bits(16));
    message.nonce = reader.read_bits(32);
    return reader.ok() && message.version == kProtocolVersion;
}

void write_server_welcome(BitWriter& writer, const ServerWelcome& message) {
    writer.write_bits(message.entity_id, 16);
    writer.write_bits(message.tick_rate, 16);
    writer.write_bits(message.server_tick, 32);
    writer.write_bits(message.nonce, 32);
}

bool read_server_welcome(BitReader& reader, ServerWelcome& message) {
    message.entity_id = static_cast<EntityId>(reader.read_bits(16));
    message.tick_rate = static_cast<uint16_t>(reader.read_bits(16));
    message.server_tick = reader.read_bits(32);
    message.nonce = reader.read_bits(32);
    return reader.ok() && message.entity_id != 0;
}

void write_input_frame(BitWriter& writer, const InputFrame& message) {
    const uint8_t count = std::min<uint8_t>(message.count, kMaxInputsPerFrame);
    writer.write_bits(count, 4);
    for (uint8_t i = 0; i < count; ++i) {
        const PlayerInput& input = message.inputs[i];
        writer.write_bits(input.tick, 32);
        writer.write_bits(input.buttons, 8);
        writer.write_signed(input.move_x, 8);
        writer.write_signed(input.move_y, 8);
        writer.write_bits(input.yaw_q, 16);
    }
}

bool read_input_frame(BitReader& reader, InputFrame& message) {
    message.count = static_cast<uint8_t>(reader.read_bits(4));
    if (!reader.ok() || message.count == 0 || message.count > kMaxInputsPerFrame) {
        reader.set_error();
        return false;
    }
    for (uint8_t i = 0; i < message.count; ++i) {
        PlayerInput& input = message.inputs[i];
        input.tick = reader.read_bits(32);
        input.buttons = static_cast<uint8_t>(reader.read_bits(8));
        input.move_x = static_cast<int8_t>(reader.read_signed(8));
        input.move_y = static_cast<int8_t>(reader.read_signed(8));
        input.yaw_q = static_cast<uint16_t>(reader.read_bits(16));
        if (!reader.ok()) {
            return false;
        }
    }
    return true;
}

void write_ack_snapshot(BitWriter& writer, const AckSnapshot& message) {
    writer.write_bits(message.tick, 32);
    writer.write_bits(static_cast<uint32_t>(message.world_hash & 0xFFFFFFFFu), 32);
    writer.write_bits(static_cast<uint32_t>(message.world_hash >> 32), 32);
}

bool read_ack_snapshot(BitReader& reader, AckSnapshot& message) {
    message.tick = reader.read_bits(32);
    const uint64_t low = reader.read_bits(32);
    const uint64_t high = reader.read_bits(32);
    message.world_hash = low | (high << 32);
    return reader.ok();
}

void write_control(BitWriter& writer, const ControlMessage& message) {
    writer.write_bits(static_cast<uint32_t>(message.subtype), 2);
    if (message.subtype == ControlSubtype::ResyncRequest) {
        writer.write_bits(message.last_tick, 32);
        writer.write_bits(message.reason, 8);
    } else {
        writer.write_bits(message.reason, 8);
    }
}

bool read_control(BitReader& reader, ControlMessage& message) {
    const uint32_t subtype = reader.read_bits(2);
    if (!reader.ok() || subtype > 1) {
        reader.set_error();
        return false;
    }
    message.subtype = static_cast<ControlSubtype>(subtype);
    if (message.subtype == ControlSubtype::ResyncRequest) {
        message.last_tick = reader.read_bits(32);
        message.reason = static_cast<uint8_t>(reader.read_bits(8));
    } else {
        message.reason = static_cast<uint8_t>(reader.read_bits(8));
    }
    return reader.ok();
}

void write_event(BitWriter& writer, const EventMessage& message) {
    writer.write_bits(message.event_id, 32);
    writer.write_bits(message.channel, 8);
    const size_t length = std::min<size_t>(message.text.size(), 255);
    writer.write_bits(static_cast<uint32_t>(length), 8);
    writer.write_bytes(message.text.data(), length);
}

bool read_event(BitReader& reader, EventMessage& message) {
    message.event_id = reader.read_bits(32);
    message.channel = static_cast<uint8_t>(reader.read_bits(8));
    const uint32_t length = reader.read_bits(8);
    if (!reader.ok()) {
        return false;
    }
    message.text.resize(length);
    if (length > 0 && !reader.read_bytes(message.text.data(), length)) {
        return false;
    }
    return true;
}

uint16_t quantize_position(Fixed value) {
    int64_t raw = value.raw();
    if (raw < 0) {
        raw = 0;
    }
    int64_t quant = raw >> 8;
    if (quant > 65535) {
        quant = 65535;
    }
    return static_cast<uint16_t>(quant);
}

Fixed dequantize_position(uint16_t value) {
    return Fixed::from_raw(static_cast<int32_t>(value) << 8);
}

uint16_t quantize_velocity(Fixed value) {
    constexpr int64_t kOffset = int64_t(16) << 16;
    int64_t raw = static_cast<int64_t>(value.raw()) + kOffset;
    raw = std::clamp<int64_t>(raw, 0, kOffset * 2 - 1);
    return static_cast<uint16_t>(raw / 512);
}

Fixed dequantize_velocity(uint16_t value) {
    constexpr int32_t kOffset = int32_t(16) << 16;
    return Fixed::from_raw(static_cast<int32_t>(value) * 512 - kOffset);
}

uint16_t quantize_yaw(uint16_t yaw) { return static_cast<uint16_t>(yaw >> 7); }

uint16_t dequantize_yaw(uint16_t yaw) {
    return static_cast<uint16_t>(std::min<uint32_t>(yaw, 511) << 7);
}

void canonicalize(World& world) {
    for (uint16_t i = 0; i < world.count(); ++i) {
        EntityState& e = world.entities()[i];
        e.pos = Vec3(dequantize_position(quantize_position(e.pos.x)),
                     dequantize_position(quantize_position(e.pos.y)),
                     dequantize_position(quantize_position(e.pos.z)));
        e.vel = Vec3(dequantize_velocity(quantize_velocity(e.vel.x)),
                     dequantize_velocity(quantize_velocity(e.vel.y)),
                     dequantize_velocity(quantize_velocity(e.vel.z)));
        e.yaw_q = dequantize_yaw(quantize_yaw(e.yaw_q));
    }
}

void write_snapshot_full(const World& world, Tick tick, BitWriter& writer) {
    writer.write_bits(tick, 32);
    const uint16_t count = world.count();
    writer.write_bits(count, 9);
    for (uint16_t i = 0; i < count; ++i) {
        const EntityState& e = world.entities()[i];
        writer.write_bits(e.id, 16);
        writer.write_bits(quantize_position(e.pos.x), 16);
        writer.write_bits(quantize_position(e.pos.y), 16);
        writer.write_bits(quantize_position(e.pos.z), 16);
        writer.write_bits(quantize_velocity(e.vel.x), 12);
        writer.write_bits(quantize_velocity(e.vel.y), 12);
        writer.write_bits(quantize_velocity(e.vel.z), 12);
        writer.write_bits(quantize_yaw(e.yaw_q), 9);
        writer.write_bits(e.anim, 8);
        writer.write_bits(e.health, 8);
    }
}

bool read_snapshot_full(BitReader& reader, World& world, Tick* tick_out) {
    const Tick tick = reader.read_bits(32);
    const uint32_t count = reader.read_bits(9);
    if (!reader.ok() || count > kMaxEntities) {
        reader.set_error();
        return false;
    }
    World fresh;
    fresh.set_entity_count(static_cast<uint16_t>(count));
    for (uint32_t i = 0; i < count; ++i) {
        EntityState& e = fresh.entities()[i];
        e.id = static_cast<EntityId>(reader.read_bits(16));
        e.pos.x = dequantize_position(static_cast<uint16_t>(reader.read_bits(16)));
        e.pos.y = dequantize_position(static_cast<uint16_t>(reader.read_bits(16)));
        e.pos.z = dequantize_position(static_cast<uint16_t>(reader.read_bits(16)));
        e.vel.x = dequantize_velocity(static_cast<uint16_t>(reader.read_bits(12)));
        e.vel.y = dequantize_velocity(static_cast<uint16_t>(reader.read_bits(12)));
        e.vel.z = dequantize_velocity(static_cast<uint16_t>(reader.read_bits(12)));
        e.yaw_q = dequantize_yaw(static_cast<uint16_t>(reader.read_bits(9)));
        e.anim = static_cast<uint8_t>(reader.read_bits(8));
        e.health = static_cast<uint8_t>(reader.read_bits(8));
        if (!reader.ok() || e.id == 0) {
            reader.set_error();
            return false;
        }
    }
    if (tick_out != nullptr) {
        *tick_out = tick;
    }
    world = fresh;
    return true;
}

namespace {

bool changed_fields(const EntityState& baseline, const EntityState& current, uint8_t& mask) {
    mask = 0;
    if (baseline.id != current.id) {
        mask |= kFieldId;
    }
    if (quantize_position(baseline.pos.x) != quantize_position(current.pos.x) ||
        quantize_position(baseline.pos.y) != quantize_position(current.pos.y) ||
        quantize_position(baseline.pos.z) != quantize_position(current.pos.z)) {
        mask |= kFieldPosition;
    }
    if (quantize_velocity(baseline.vel.x) != quantize_velocity(current.vel.x) ||
        quantize_velocity(baseline.vel.y) != quantize_velocity(current.vel.y) ||
        quantize_velocity(baseline.vel.z) != quantize_velocity(current.vel.z)) {
        mask |= kFieldVelocity;
    }
    if (quantize_yaw(baseline.yaw_q) != quantize_yaw(current.yaw_q)) {
        mask |= kFieldYaw;
    }
    if (baseline.anim != current.anim) {
        mask |= kFieldAnim;
    }
    if (baseline.health != current.health) {
        mask |= kFieldHealth;
    }
    return mask != 0;
}

void write_entity_fields(BitWriter& writer, const EntityState& e, uint8_t mask) {
    if ((mask & kFieldPosition) != 0) {
        writer.write_bits(quantize_position(e.pos.x), 16);
        writer.write_bits(quantize_position(e.pos.y), 16);
        writer.write_bits(quantize_position(e.pos.z), 16);
    }
    if ((mask & kFieldVelocity) != 0) {
        writer.write_bits(quantize_velocity(e.vel.x), 12);
        writer.write_bits(quantize_velocity(e.vel.y), 12);
        writer.write_bits(quantize_velocity(e.vel.z), 12);
    }
    if ((mask & kFieldYaw) != 0) {
        writer.write_bits(quantize_yaw(e.yaw_q), 9);
    }
    if ((mask & kFieldAnim) != 0) {
        writer.write_bits(e.anim, 8);
    }
    if ((mask & kFieldHealth) != 0) {
        writer.write_bits(e.health, 8);
    }
}

} // namespace

void write_snapshot_delta(const World& baseline, const World& current, Tick baseline_tick,
                          Tick tick, BitWriter& writer, uint8_t fidelity_stride) {
    if (fidelity_stride == 0) {
        fidelity_stride = 1;
    }
    writer.write_bits(baseline_tick, 32);
    writer.write_bits(tick, 32);

    std::array<uint8_t, kMaxEntities> masks{};
    uint32_t changed = 0;
    for (uint16_t i = 0; i < current.count(); ++i) {
        const EntityState& before = i < baseline.count() ? baseline.entities()[i] : EntityState{};
        EntityState after = current.entities()[i];
        uint8_t mask = 0;
        if (!changed_fields(before, after, mask)) {
            continue;
        }
        const bool is_new = (mask & kFieldId) != 0;
        if (!is_new && fidelity_stride > 1 &&
            ((static_cast<uint32_t>(i) + tick) % fidelity_stride) != 0) {
            continue;
        }
        masks[i] = mask;
        ++changed;
    }

    writer.write_varint(changed);
    int32_t previous_index = -1;
    for (uint16_t i = 0; i < current.count(); ++i) {
        const uint8_t mask = masks[i];
        if (mask == 0) {
            continue;
        }
        const EntityState& e = current.entities()[i];
        writer.write_varint(static_cast<uint64_t>(static_cast<int32_t>(i) - previous_index));
        previous_index = static_cast<int32_t>(i);
        writer.write_bits(mask, 6);
        if ((mask & kFieldId) != 0) {
            writer.write_bits(e.id, 16);
        }
        write_entity_fields(writer, e, mask);
    }
}

bool read_snapshot_delta(BitReader& reader, World& baseline_in_out, Tick* baseline_tick_out,
                         Tick* tick_out) {
    const Tick baseline_tick = reader.read_bits(32);
    const Tick tick = reader.read_bits(32);
    const uint64_t changed = reader.read_varint();
    if (!reader.ok() || changed > kMaxEntities) {
        reader.set_error();
        return false;
    }
    int32_t previous_index = -1;
    for (uint64_t n = 0; n < changed; ++n) {
        const uint64_t delta = reader.read_varint();
        if (!reader.ok() || delta == 0 || delta > kMaxEntities) {
            reader.set_error();
            return false;
        }
        const int32_t index = previous_index + static_cast<int32_t>(delta);
        if (index < 0 || index >= kMaxEntities) {
            reader.set_error();
            return false;
        }
        previous_index = index;
        const uint8_t mask = static_cast<uint8_t>(reader.read_bits(6));
        if (!reader.ok() || mask == 0) {
            reader.set_error();
            return false;
        }
        EntityState& e = baseline_in_out.entities()[static_cast<size_t>(index)];
        if ((mask & kFieldId) != 0) {
            const EntityId id = static_cast<EntityId>(reader.read_bits(16));
            if (!reader.ok() || id == 0) {
                reader.set_error();
                return false;
            }
            e = EntityState{};
            e.id = id;
        } else if (e.id == 0) {
            reader.set_error();
            return false;
        }
        if ((mask & kFieldPosition) != 0) {
            e.pos.x = dequantize_position(static_cast<uint16_t>(reader.read_bits(16)));
            e.pos.y = dequantize_position(static_cast<uint16_t>(reader.read_bits(16)));
            e.pos.z = dequantize_position(static_cast<uint16_t>(reader.read_bits(16)));
        }
        if ((mask & kFieldVelocity) != 0) {
            e.vel.x = dequantize_velocity(static_cast<uint16_t>(reader.read_bits(12)));
            e.vel.y = dequantize_velocity(static_cast<uint16_t>(reader.read_bits(12)));
            e.vel.z = dequantize_velocity(static_cast<uint16_t>(reader.read_bits(12)));
        }
        if ((mask & kFieldYaw) != 0) {
            e.yaw_q = dequantize_yaw(static_cast<uint16_t>(reader.read_bits(9)));
        }
        if ((mask & kFieldAnim) != 0) {
            e.anim = static_cast<uint8_t>(reader.read_bits(8));
        }
        if ((mask & kFieldHealth) != 0) {
            e.health = static_cast<uint8_t>(reader.read_bits(8));
        }
        if (!reader.ok()) {
            return false;
        }
        if (static_cast<uint32_t>(index) + 1 > baseline_in_out.count()) {
            baseline_in_out.set_entity_count(static_cast<uint16_t>(index + 1));
        }
    }
    if (baseline_tick_out != nullptr) {
        *baseline_tick_out = baseline_tick;
    }
    if (tick_out != nullptr) {
        *tick_out = tick;
    }
    return true;
}

std::vector<uint8_t> serialize_snapshot_full(const World& world, Tick tick) {
    BitWriter writer(1200);
    write_snapshot_full(world, tick, writer);
    writer.align();
    return writer.data();
}

std::vector<uint8_t> serialize_snapshot_delta(const World& baseline, const World& current,
                                              Tick baseline_tick, Tick tick,
                                              uint8_t fidelity_stride) {
    BitWriter writer(1200);
    write_snapshot_delta(baseline, current, baseline_tick, tick, writer, fidelity_stride);
    writer.align();
    return writer.data();
}

} // namespace netsync
