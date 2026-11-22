#include "netsync/client.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace netsync {
namespace {

uint64_t read_world_hash(BitReader& reader) {
    const uint64_t low = reader.read_bits(32);
    const uint64_t high = reader.read_bits(32);
    return low | (high << 32);
}

constexpr double kTickIntervalUsDouble = static_cast<double>(kTickIntervalUs);

} // namespace

Client::Client(ITransport* transport, Endpoint server, const ClientConfig& config, uint64_t now_us)
    : connection_(transport, server, ConnectionConfig{}, now_us), config_(config), now_us_(now_us) {
    connection_.on_message = [this](PacketType type, const uint8_t* payload, size_t length) {
        handle_message(type, payload, length);
    };
    send_hello();
}

Client::~Client() = default;

void Client::update(uint64_t now_us) {
    now_us_ = now_us;
    connection_.update(now_us);
    if (!joined_) {
        if (now_us - last_hello_us_ >= 100'000) {
            send_hello();
        }
        return;
    }
    if (has_world_) {
        catch_up();
    }
}

void Client::send_hello() {
    ClientHello hello;
    hello.version = kProtocolVersion;
    hello.tick_rate = config_.tick_rate;
    hello.nonce = 0x5EED0000u | (++hello_count_ & 0xFFFFu);
    nonce_ = hello.nonce;
    BitWriter writer(32);
    write_client_hello(writer, hello);
    writer.align();
    std::vector<uint8_t> payload(writer.data().begin(),
                                 writer.data().begin() +
                                     static_cast<std::ptrdiff_t>(writer.bytes_written()));
    connection_.send(PacketType::Hello, payload, false);
    last_hello_us_ = now_us_;
}

void Client::send_ack(Tick tick, uint64_t hash) {
    AckSnapshot ack;
    ack.tick = tick;
    ack.world_hash = hash;
    BitWriter writer(32);
    write_ack_snapshot(writer, ack);
    writer.align();
    std::vector<uint8_t> payload(writer.data().begin(),
                                 writer.data().begin() +
                                     static_cast<std::ptrdiff_t>(writer.bytes_written()));
    connection_.send(PacketType::AckSnapshot, payload, false);
}

void Client::send_input_frame(Tick newest_tick) {
    InputFrame frame;
    frame.count = 0;
    std::array<PlayerInput, kMaxInputsPerFrame> ordered{};
    uint8_t count = 0;
    for (int back = kMaxInputsPerFrame - 1; back >= 0; --back) {
        const Tick tick = static_cast<Tick>(newest_tick - static_cast<Tick>(back));
        const PredictedFrame* candidate = frame_at(tick);
        if (candidate != nullptr && candidate->input_valid && candidate->tick == tick) {
            ordered[count++] = candidate->input;
        }
    }
    frame.count = count;
    for (uint8_t i = 0; i < count; ++i) {
        frame.inputs[i] = ordered[i];
    }
    if (frame.count == 0) {
        return;
    }
    BitWriter writer(128);
    write_input_frame(writer, frame);
    writer.align();
    std::vector<uint8_t> payload(writer.data().begin(),
                                 writer.data().begin() +
                                     static_cast<std::ptrdiff_t>(writer.bytes_written()));
    connection_.send(PacketType::InputFrame, payload, false);
}

void Client::request_resync(int reason) {
    if (reason == 1) {
        ++resync_reason_decode_;
    } else if (reason == 2) {
        ++resync_reason_baseline_;
    } else if (reason == 3) {
        ++resync_reason_hash_;
    } else if (reason == 4) {
        ++resync_reason_gap_;
    }
    if (now_us_ - last_resync_us_ < 250'000) {
        return;
    }
    last_resync_us_ = now_us_;
    awaiting_full_ = true;
    ++resyncs_;
    ControlMessage message;
    message.subtype = ControlSubtype::ResyncRequest;
    message.last_tick = latest_tick_;
    message.reason = 2;
    BitWriter writer(32);
    write_control(writer, message);
    writer.align();
    std::vector<uint8_t> payload(writer.data().begin(),
                                 writer.data().begin() +
                                     static_cast<std::ptrdiff_t>(writer.bytes_written()));
    connection_.send(PacketType::Control, payload, false);
}

void Client::handle_message(PacketType type, const uint8_t* payload, size_t length) {
    BitReader reader(payload, length);
    switch (type) {
    case PacketType::Welcome:
        handle_welcome(reader);
        break;
    case PacketType::SnapshotFull:
        handle_snapshot_full(reader);
        break;
    case PacketType::SnapshotDelta:
        handle_snapshot_delta(reader);
        break;
    case PacketType::Control:
        handle_control(reader);
        break;
    case PacketType::Event:
        handle_event(reader);
        break;
    default:
        break;
    }
}

void Client::handle_welcome(BitReader& reader) {
    ServerWelcome welcome;
    if (!read_server_welcome(reader, welcome)) {
        return;
    }
    joined_ = true;
    entity_id_ = welcome.entity_id;
    if (!has_world_) {
        tick_ = welcome.server_tick + 1;
    }
}

void Client::handle_snapshot_full(BitReader& reader) {
    World world;
    Tick tick = 0;
    if (!read_snapshot_full(reader, world, &tick)) {
        request_resync(1);
        return;
    }
    reader.align();
    const uint64_t hash = read_world_hash(reader);
    if (!reader.ok()) {
        request_resync(1);
        return;
    }
    apply_snapshot(tick, world, hash, true);
}

void Client::handle_snapshot_delta(BitReader& reader) {
    if (awaiting_full_) {
        return;
    }
    BitReader probe(reader);
    const Tick baseline_tick = probe.read_bits(32);
    (void)probe.read_bits(32);
    if (!probe.ok()) {
        request_resync(1);
        return;
    }
    const World* baseline = snapshots_.find(baseline_tick);
    if (baseline == nullptr) {
        request_resync(2);
        return;
    }
    World world = *baseline;
    Tick read_baseline = 0;
    Tick tick = 0;
    if (!read_snapshot_delta(reader, world, &read_baseline, &tick) ||
        read_baseline != baseline_tick) {
        request_resync(1);
        return;
    }
    reader.align();
    const uint64_t hash = read_world_hash(reader);
    if (!reader.ok()) {
        request_resync(1);
        return;
    }
    apply_snapshot(tick, world, hash, false);
}

void Client::handle_control(BitReader& reader) {
    ControlMessage message;
    if (!read_control(reader, message)) {
        return;
    }
    if (message.subtype == ControlSubtype::Disconnect) {
        joined_ = false;
        has_world_ = false;
        awaiting_full_ = true;
    }
}

void Client::handle_event(BitReader& reader) {
    EventMessage message;
    if (read_event(reader, message)) {
        last_event_ = message.text;
    }
}

void Client::apply_snapshot(Tick tick, const World& world, uint64_t hash, bool full) {
    if (!joined_) {
        return;
    }
    const bool newest = !has_snapshot_ || static_cast<int32_t>(tick - latest_tick_) > 0;
    if (has_snapshot_ && newest && static_cast<int32_t>(tick - latest_tick_) > 90) {
        request_resync(4);
        if (!full) {
            return;
        }
    }
    if (world.hash() != hash) {
        ++desync_streak_;
        if (desync_streak_ >= config_.resync_desync_ticks) {
            request_resync(3);
        }
        return;
    }
    desync_streak_ = 0;

    snapshots_.add(tick, world, now_us_);
    ++snapshots_received_;
    if (full) {
        ++full_snapshots_received_;
        awaiting_full_ = false;
    } else {
        ++delta_snapshots_received_;
    }

    if (newest) {
        has_snapshot_ = true;
        latest_tick_ = tick;
        latest_received_us_ = now_us_;
        const double half_rtt_ticks =
            (connection_.rtt_ms() * 0.5) / (1000.0 / static_cast<double>(config_.tick_rate));
        const double sample = static_cast<double>(tick) + half_rtt_ticks -
                              static_cast<double>(now_us_) / kTickIntervalUsDouble;
        if (!offset_initialized_) {
            server_offset_ticks_ = sample;
            offset_initialized_ = true;
        } else {
            server_offset_ticks_ = 0.8 * server_offset_ticks_ + 0.2 * sample;
        }
    }

    send_ack(tick, hash);

    if (!has_world_) {
        has_world_ = true;
        predicted_world_ = world;
        if (static_cast<int32_t>(tick_ - (tick + 1)) < 0) {
            tick_ = tick + 1;
        }
    }

    if (config_.prediction) {
        if (newest) {
            reconcile(tick, world);
        }
    } else {
        predicted_world_ = world;
    }
}

void Client::catch_up() {
    if (!has_world_) {
        return;
    }
    const double estimate = estimated_server_tick();
    const double target = estimate + static_cast<double>(config_.prediction_lead_ticks);
    const Tick target_tick = target <= 0.0 ? 0 : static_cast<Tick>(std::floor(target));
    int steps = 0;
    while (static_cast<int32_t>(tick_ - target_tick) <= 0 && steps < 16) {
        simulate_tick();
        ++steps;
    }
}

void Client::simulate_tick() {
    const Tick tick = tick_;
    const PlayerInput input = make_input(tick);
    PredictedFrame& slot = frame_slot(tick);
    slot.tick = tick;
    slot.input = input;
    slot.input_valid = true;
    slot.state_valid = false;
    if (config_.prediction && has_world_) {
        std::vector<PlayerInput> inputs(predicted_world_.count());
        for (auto& value : inputs) {
            value.tick = tick;
        }
        if (entity_id_ >= 1 && entity_id_ <= predicted_world_.count()) {
            inputs[entity_id_ - 1] = input;
        }
        predicted_world_.step(tick, inputs);
        canonicalize(predicted_world_);
        const EntityState* local = predicted_world_.get(entity_id_);
        if (local != nullptr) {
            slot.local = *local;
            slot.world_hash = predicted_world_.hash();
            slot.state_valid = true;
        }
    }
    tick_ = tick + 1;
    send_input_frame(tick);
}

PlayerInput Client::make_input(Tick tick) const {
    PlayerInput input;
    input.tick = tick;
    static constexpr int8_t kDirections[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
    const uint32_t segment = (tick / 90u + static_cast<uint32_t>(entity_id_) * 7u) % 4u;
    input.move_x = kDirections[segment][0];
    input.move_y = kDirections[segment][1];
    input.yaw_q = static_cast<uint16_t>(segment * 16384u);
    input.buttons = static_cast<uint8_t>(((tick / 180u) % 2u) == 0 ? kButtonSprint : 0);
    return input;
}

void Client::reconcile(Tick tick, const World& authoritative) {
    const EntityState* server_local = authoritative.get(entity_id_);
    const PredictedFrame* frame = frame_at(tick);
    if (server_local == nullptr || frame == nullptr || !frame->state_valid) {
        return;
    }
    const Fixed dx = frame->local.pos.x - server_local->pos.x;
    const Fixed dy = frame->local.pos.y - server_local->pos.y;
    const Fixed dz = frame->local.pos.z - server_local->pos.z;
    const Fixed error_sq = dx * dx + dy * dy + dz * dz;
    const Fixed threshold = Fixed::from_float(config_.correction_threshold);
    if (error_sq <= threshold * threshold) {
        return;
    }
    const double error = std::sqrt(static_cast<double>(error_sq.to_float()));
    ++corrections_;
    total_correction_ += error;
    max_correction_ = std::max(max_correction_, error);
    rebase_and_replay(tick, authoritative);
}

void Client::rebase_and_replay(Tick tick, const World& authoritative) {
    predicted_world_ = authoritative;
    canonicalize(predicted_world_);
    for (Tick replay = tick + 1; static_cast<int32_t>(replay - tick_) < 0; ++replay) {
        PlayerInput input = input_at(replay);
        input.tick = replay;
        std::vector<PlayerInput> inputs(predicted_world_.count());
        for (auto& value : inputs) {
            value.tick = replay;
        }
        if (entity_id_ >= 1 && entity_id_ <= predicted_world_.count()) {
            inputs[entity_id_ - 1] = input;
        }
        predicted_world_.step(replay, inputs);
        canonicalize(predicted_world_);
        PredictedFrame& slot = frame_slot(replay);
        const EntityState* local = predicted_world_.get(entity_id_);
        if (slot.input_valid && local != nullptr) {
            slot.local = *local;
            slot.world_hash = predicted_world_.hash();
            slot.state_valid = true;
        }
    }
}

Client::PredictedFrame* Client::frame_at(Tick tick) {
    PredictedFrame& frame = frames_[tick % frames_.size()];
    return frame.tick == tick ? &frame : nullptr;
}

Client::PredictedFrame& Client::frame_slot(Tick tick) { return frames_[tick % frames_.size()]; }

const Client::PredictedFrame* Client::frame_at(Tick tick) const {
    const PredictedFrame& frame = frames_[tick % frames_.size()];
    return frame.tick == tick ? &frame : nullptr;
}

PlayerInput Client::input_at(Tick tick) const {
    const PredictedFrame* frame = frame_at(tick);
    if (frame != nullptr && frame->input_valid) {
        return frame->input;
    }
    PlayerInput neutral;
    neutral.tick = tick;
    return neutral;
}

bool Client::predicted_state_at(Tick tick, EntityState& out) const {
    const PredictedFrame* frame = frame_at(tick);
    if (frame == nullptr || !frame->state_valid) {
        return false;
    }
    out = frame->local;
    return true;
}

uint64_t Client::predicted_hash_at(Tick tick) const {
    const PredictedFrame* frame = frame_at(tick);
    if (frame == nullptr || !frame->state_valid) {
        return 0;
    }
    return frame->world_hash;
}

bool Client::local_state(EntityState& out) const {
    if (!has_world_) {
        return false;
    }
    if (config_.prediction) {
        const EntityState* local = predicted_world_.get(entity_id_);
        if (local != nullptr) {
            out = *local;
            return true;
        }
    }
    if (snapshots_.empty()) {
        return false;
    }
    const EntityState* local = snapshots_.latest().get(entity_id_);
    if (local == nullptr) {
        return false;
    }
    out = *local;
    return true;
}

double Client::estimated_server_tick() const {
    if (!offset_initialized_) {
        return 0.0;
    }
    return static_cast<double>(now_us_) / kTickIntervalUsDouble + server_offset_ticks_;
}

Tick Client::render_tick() const {
    if (!has_snapshot_) {
        return latest_tick_;
    }
    double target = estimated_server_tick();
    if (config_.interp_ms > 0) {
        target -= static_cast<double>(config_.interp_ms) * 60.0 / 1000.0;
    }
    if (target < 0.0) {
        target = 0.0;
    }
    return static_cast<Tick>(std::llround(target));
}

World Client::render_world() const {
    if (snapshots_.empty()) {
        return predicted_world_;
    }
    if (config_.interp_ms == 0) {
        return snapshots_.latest();
    }
    const Tick target = render_tick();
    const uint32_t max_extrapolation_ticks =
        static_cast<uint32_t>(config_.max_extrapolation_ms) * config_.tick_rate / 1000u;
    return snapshots_.sample(static_cast<double>(target), max_extrapolation_ticks);
}

bool Client::remote_world_at(Tick tick, World& out) const {
    const World* world = snapshots_.find(tick);
    if (world == nullptr) {
        return false;
    }
    out = *world;
    return true;
}

void Client::send_chat(const std::string& text) {
    EventMessage message;
    message.event_id = static_cast<uint32_t>(now_us_ & 0x7FFFFFFFu);
    message.channel = 1;
    message.text = text;
    BitWriter writer(64 + text.size());
    write_event(writer, message);
    writer.align();
    std::vector<uint8_t> payload(writer.data().begin(),
                                 writer.data().begin() +
                                     static_cast<std::ptrdiff_t>(writer.bytes_written()));
    connection_.send_reliable(payload);
}

const World& Client::latest_snapshot() const {
    static const World empty;
    if (snapshots_.empty()) {
        return has_world_ ? predicted_world_ : empty;
    }
    return snapshots_.latest();
}

} // namespace netsync
