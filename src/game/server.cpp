#include "netsync/server.hpp"

#include <algorithm>
#include <cmath>

#include "netsync/protocol.hpp"

namespace netsync {
namespace {

constexpr size_t kHistoryLimit = 2048;
constexpr size_t kTransmittedLimit = 64;
constexpr uint64_t kForceFullAfterNoAckUs = 1'000'000;

} // namespace

Server::Server(const ServerConfig& config, uint64_t now_us)
    : config_(config), now_us_(now_us), next_tick_us_(now_us + kTickIntervalUs) {
    entity_count_ = std::clamp<uint16_t>(config_.entity_count, 1, kMaxEntities);
    for (uint16_t i = 0; i < entity_count_; ++i) {
        world_.spawn_grid(i, entity_count_);
    }
    canonicalize(world_);
    history_.emplace_back(Tick{0}, world_);
}

bool Server::accept_transport(const Endpoint& endpoint, std::unique_ptr<ITransport> transport,
                              uint64_t now_us) {
    if (sessions_.size() >= config_.max_clients) {
        return false;
    }
    auto session = std::make_unique<Session>();
    session->endpoint = endpoint;
    session->transport = std::move(transport);
    ConnectionConfig connection_config;
    connection_config.timeout_ms = config_.timeout_ms;
    connection_config.bandwidth_bytes_per_sec = config_.bandwidth_bytes_per_sec;
    session->connection =
        std::make_unique<Connection>(session->transport.get(), endpoint, connection_config, now_us);
    Session* raw = session.get();
    session->connection->on_message = [this, raw](PacketType type, const uint8_t* payload,
                                                  size_t length) {
        handle_message(*raw, type, payload, length);
    };
    sessions_.push_back(std::move(session));
    return true;
}

void Server::update(uint64_t now_us) {
    now_us_ = now_us;

    for (auto& session : sessions_) {
        if (session->active) {
            session->connection->update(now_us);
            if (session->connection->timed_out(now_us)) {
                session->active = false;
                session->welcomed = false;
                remove_controlled(session->entity);
                session->entity = 0;
            }
        }
        if (session->welcomed && session->baseline_valid &&
            now_us - session->last_ack_us > kForceFullAfterNoAckUs) {
            session->baseline_valid = false;
            session->throttle_snapshots = true;
        }
    }

    advance_to(now_us);
}

void Server::advance_to(uint64_t now_us) {
    int steps = 0;
    while (now_us >= next_tick_us_ && steps < 8) {
        run_tick();
        next_tick_us_ += kTickIntervalUs;
        ++steps;
    }
    if (now_us >= next_tick_us_) {
        next_tick_us_ = now_us + kTickIntervalUs;
    }
}

void Server::run_tick() {
    const Tick next = tick_ + 1;
    std::vector<PlayerInput> inputs(entity_count_);
    for (auto& input : inputs) {
        input.tick = next;
    }

    for (auto& session : sessions_) {
        if (!session->active || !session->welcomed || session->entity == 0) {
            continue;
        }
        if (session->entity <= entity_count_) {
            inputs[session->entity - 1] = choose_input(*session, next);
        }
    }
    for (uint16_t i = 0; i < entity_count_; ++i) {
        if (!controlled_[i]) {
            inputs[i] = bot_input(static_cast<EntityId>(i + 1), next);
        }
    }

    world_.step(next, inputs);
    canonicalize(world_);
    tick_ = next;
    history_.emplace_back(tick_, world_);
    while (history_.size() > kHistoryLimit) {
        history_.pop_front();
    }

    for (auto& session : sessions_) {
        if (session->active && session->welcomed) {
            send_snapshot(*session, false);
            auto& buffer = session->input_buffer;
            for (auto it = buffer.begin(); it != buffer.end();) {
                if (static_cast<int32_t>(it->first - tick_) <= 0) {
                    it = buffer.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
}

PlayerInput Server::choose_input(Session& session, Tick tick) {
    auto it = session.input_buffer.find(tick);
    if (it != session.input_buffer.end()) {
        PlayerInput input = it->second;
        input.tick = tick;
        session.last_input = input;
        session.has_last_input = true;
        return input;
    }
    if (session.has_last_input) {
        PlayerInput input = session.last_input;
        input.tick = tick;
        return input;
    }
    PlayerInput neutral;
    neutral.tick = tick;
    return neutral;
}

PlayerInput Server::bot_input(EntityId entity, Tick tick) const {
    PlayerInput input;
    input.tick = tick;
    if (!config_.enable_bots) {
        return input;
    }
    static constexpr int8_t kDirections[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
    const uint32_t segment =
        (tick / 90u + static_cast<uint32_t>(entity) * 7u + config_.bot_seed) % 4u;
    const bool active =
        ((tick + static_cast<uint32_t>(entity) * 13u + config_.bot_seed * 17u) % 90u) < 20u;
    if (active) {
        input.move_x = kDirections[segment][0];
        input.move_y = kDirections[segment][1];
        input.buttons = static_cast<uint8_t>((segment & 1u) != 0 ? kButtonSprint : 0);
    }
    input.yaw_q = static_cast<uint16_t>(segment * 16384u);
    return input;
}

EntityId Server::allocate_entity() {
    for (uint16_t id = 1; id <= entity_count_; ++id) {
        if (!controlled_[id - 1]) {
            controlled_[id - 1] = true;
            return id;
        }
    }
    if (entity_count_ < kMaxEntities) {
        ++entity_count_;
        world_.spawn_grid(static_cast<uint16_t>(entity_count_ - 1), entity_count_);
        controlled_[entity_count_ - 1] = true;
        return entity_count_;
    }
    return 0;
}

void Server::remove_controlled(EntityId entity) {
    if (entity >= 1 && entity <= kMaxEntities) {
        controlled_[entity - 1] = false;
    }
}

void Server::handle_message(Session& session, PacketType type, const uint8_t* payload,
                            size_t length) {
    session.throttle_snapshots = false;
    BitReader reader(payload, length);
    switch (type) {
    case PacketType::Hello:
        handle_hello(session, reader);
        break;
    case PacketType::InputFrame:
        handle_input_frame(session, reader);
        break;
    case PacketType::AckSnapshot:
        handle_ack(session, reader);
        break;
    case PacketType::Control:
        handle_control(session, reader);
        break;
    default:
        break;
    }
}

void Server::handle_hello(Session& session, BitReader& reader) {
    ClientHello hello;
    if (!read_client_hello(reader, hello)) {
        return;
    }
    if (!session.active) {
        session.active = true;
        session.baseline_valid = false;
    }
    if (session.entity == 0) {
        const EntityId entity = allocate_entity();
        if (entity == 0) {
            return;
        }
        session.entity = entity;
        session.welcomed = true;
        session.nonce = hello.nonce;
        session.input_buffer.clear();
        session.has_last_input = false;
        session.last_acked_tick = tick_;
        session.last_ack_us = now_us_;
        send_welcome(session);
        send_snapshot(session, true);
    } else {
        session.welcomed = true;
        session.nonce = hello.nonce;
        send_welcome(session);
        send_snapshot(session, true);
    }
}

void Server::handle_input_frame(Session& session, BitReader& reader) {
    InputFrame frame;
    if (!read_input_frame(reader, frame)) {
        return;
    }
    for (uint8_t i = 0; i < frame.count; ++i) {
        const PlayerInput& input = frame.inputs[i];
        if (static_cast<int32_t>(input.tick - tick_) <= 0) {
            continue;
        }
        session.input_buffer[input.tick] = input;
        if (!session.has_last_input ||
            static_cast<int32_t>(input.tick - session.last_input.tick) > 0) {
            session.last_input = input;
            session.has_last_input = true;
        }
    }
    while (session.input_buffer.size() > 64) {
        session.input_buffer.erase(session.input_buffer.begin());
    }
}

void Server::handle_ack(Session& session, BitReader& reader) {
    AckSnapshot ack;
    if (!read_ack_snapshot(reader, ack) || !session.welcomed) {
        return;
    }
    if (static_cast<int32_t>(ack.tick - session.last_acked_tick) <= 0) {
        return;
    }
    const TransmittedSnapshot* found = nullptr;
    for (auto it = session.transmitted.rbegin(); it != session.transmitted.rend(); ++it) {
        if (it->tick == ack.tick) {
            found = &*it;
            break;
        }
    }
    if (found == nullptr) {
        return;
    }
    if (found->hash != ack.world_hash) {
        session.baseline_valid = false;
        ++session.resyncs;
        return;
    }
    session.baseline_world = found->world;
    session.baseline_tick = ack.tick;
    session.baseline_valid = true;
    session.last_acked_tick = ack.tick;
    session.last_ack_us = now_us_;
}

void Server::handle_control(Session& session, BitReader& reader) {
    ControlMessage message;
    if (!read_control(reader, message)) {
        return;
    }
    if (message.subtype == ControlSubtype::ResyncRequest) {
        session.baseline_valid = false;
        ++session.resyncs;
        session.last_ack_us = now_us_;
        send_snapshot(session, true);
    } else if (message.subtype == ControlSubtype::Disconnect) {
        session.active = false;
        session.welcomed = false;
        remove_controlled(session.entity);
        session.entity = 0;
    }
}

void Server::send_welcome(Session& session) {
    ServerWelcome welcome;
    welcome.entity_id = session.entity;
    welcome.tick_rate = kTickRate;
    welcome.server_tick = tick_;
    welcome.nonce = session.nonce;
    BitWriter writer(64);
    write_server_welcome(writer, welcome);
    writer.align();
    std::vector<uint8_t> payload(writer.data().begin(),
                                 writer.data().begin() +
                                     static_cast<std::ptrdiff_t>(writer.bytes_written()));
    session.connection->send(PacketType::Welcome, payload, false);
}

void Server::send_snapshot(Session& session, bool force_full) {
    if (!session.active || !session.welcomed || session.entity == 0) {
        return;
    }
    if (session.throttle_snapshots && !force_full) {
        return;
    }
    if (session.fidelity_stride > 1 && now_us_ - session.last_drop_us > 1'000'000) {
        session.fidelity_stride = 1;
    }

    bool full = force_full || !session.baseline_valid;
    BitWriter snapshot(4096);
    World client_view;
    if (full) {
        write_snapshot_full(world_, tick_, snapshot);
        snapshot.align();
        client_view = world_;
    } else {
        write_snapshot_delta(session.baseline_world, world_, session.baseline_tick, tick_, snapshot,
                             session.fidelity_stride);
        snapshot.align();
        std::vector<uint8_t> bytes(snapshot.data().begin(),
                                   snapshot.data().begin() +
                                       static_cast<std::ptrdiff_t>(snapshot.bytes_written()));
        BitReader probe(bytes);
        client_view = session.baseline_world;
        Tick baseline_tick = 0;
        Tick tick = 0;
        if (!read_snapshot_delta(probe, client_view, &baseline_tick, &tick)) {
            full = true;
            snapshot.reset();
            write_snapshot_full(world_, tick_, snapshot);
            snapshot.align();
            client_view = world_;
        }
    }

    const uint64_t hash = client_view.hash();
    snapshot.write_bits(static_cast<uint32_t>(hash & 0xFFFFFFFFu), 32);
    snapshot.write_bits(static_cast<uint32_t>(hash >> 32), 32);
    snapshot.align();

    std::vector<uint8_t> payload(snapshot.data().begin(),
                                 snapshot.data().begin() +
                                     static_cast<std::ptrdiff_t>(snapshot.bytes_written()));
    const PacketType type = full ? PacketType::SnapshotFull : PacketType::SnapshotDelta;
    if (!session.connection->send(type, payload, true)) {
        ++session.dropped_snapshots;
        session.last_drop_us = now_us_;
        session.fidelity_stride =
            static_cast<uint8_t>(std::min<unsigned>(8, session.fidelity_stride * 2u));
        return;
    }

    session.snapshots_sent++;
    if (full) {
        ++session.full_snapshots;
        session.baseline_world = client_view;
        session.baseline_tick = tick_;
        session.baseline_valid = true;
    } else {
        ++session.delta_snapshots;
    }
    session.transmitted.push_back(TransmittedSnapshot{tick_, hash, client_view});
    while (session.transmitted.size() > kTransmittedLimit) {
        session.transmitted.pop_front();
    }
}

void Server::broadcast_event(uint8_t channel, const std::string& text) {
    EventMessage message;
    message.event_id = static_cast<uint32_t>(now_us_ & 0x7FFFFFFFu);
    message.channel = channel;
    message.text = text;
    BitWriter writer(64 + text.size());
    write_event(writer, message);
    writer.align();
    std::vector<uint8_t> payload(writer.data().begin(),
                                 writer.data().begin() +
                                     static_cast<std::ptrdiff_t>(writer.bytes_written()));
    for (auto& session : sessions_) {
        if (session->active && session->welcomed) {
            session->connection->send_reliable(payload);
        }
    }
}

const World* Server::history_at(Tick tick) const {
    for (auto it = history_.rbegin(); it != history_.rend(); ++it) {
        if (it->first == tick) {
            return &it->second;
        }
    }
    return nullptr;
}

Tick Server::oldest_history_tick() const { return history_.empty() ? 0 : history_.front().first; }

size_t Server::client_count() const {
    size_t count = 0;
    for (const auto& session : sessions_) {
        if (session->active && session->welcomed) {
            ++count;
        }
    }
    return count;
}

std::vector<ServerClientStats> Server::client_stats() const {
    std::vector<ServerClientStats> stats;
    stats.reserve(sessions_.size());
    for (const auto& session : sessions_) {
        ServerClientStats entry;
        entry.endpoint = session->endpoint;
        entry.entity = session->entity;
        entry.active = session->active && session->welcomed;
        entry.bytes_sent = session->connection->bytes_sent();
        entry.snapshots_sent = session->snapshots_sent;
        entry.full_snapshots = session->full_snapshots;
        entry.delta_snapshots = session->delta_snapshots;
        entry.resyncs = session->resyncs;
        entry.dropped_snapshots = session->dropped_snapshots;
        entry.rtt_ms = session->connection->rtt_ms();
        entry.loss_rate = session->connection->loss_rate();
        stats.push_back(entry);
    }
    return stats;
}

uint64_t Server::total_bytes_sent() const {
    uint64_t total = 0;
    for (const auto& session : sessions_) {
        total += session->connection->bytes_sent();
    }
    return total;
}

uint64_t Server::total_snapshots() const {
    uint64_t total = 0;
    for (const auto& session : sessions_) {
        total += session->snapshots_sent;
    }
    return total;
}

uint64_t Server::total_full_snapshots() const {
    uint64_t total = 0;
    for (const auto& session : sessions_) {
        total += session->full_snapshots;
    }
    return total;
}

uint64_t Server::total_resyncs() const {
    uint64_t total = 0;
    for (const auto& session : sessions_) {
        total += session->resyncs;
    }
    return total;
}

} // namespace netsync
