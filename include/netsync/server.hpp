#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "netsync/connection.hpp"
#include "netsync/link.hpp"
#include "netsync/socket.hpp"
#include "netsync/types.hpp"

namespace netsync {

struct ServerConfig {
    uint16_t max_clients = 128;
    uint16_t entity_count = 64;
    bool enable_bots = true;
    bool delta_enabled = true;
    uint32_t bot_seed = 1;
    uint32_t bandwidth_bytes_per_sec = 0; // per client, 0 = unlimited
    uint32_t timeout_ms = 5000;
};

struct ServerClientStats {
    Endpoint endpoint;
    EntityId entity = 0;
    bool active = false;
    uint64_t bytes_sent = 0;
    uint64_t snapshots_sent = 0;
    uint64_t full_snapshots = 0;
    uint64_t delta_snapshots = 0;
    uint64_t resyncs = 0;
    uint64_t dropped_snapshots = 0;
    double rtt_ms = 0.0;
    double loss_rate = 0.0;
};

// 60 Hz authoritative server. Each client gets its own Connection (reliable
// events, acks, pacing) and its own delta baseline, advanced only when the
// client acknowledges a snapshot.
class Server {
  public:
    Server(const ServerConfig& config, uint64_t now_us);

    bool accept_transport(const Endpoint& endpoint, std::unique_ptr<ITransport> transport,
                          uint64_t now_us);
    void update(uint64_t now_us);
    void broadcast_event(uint8_t channel, const std::string& text);

    Tick tick() const { return tick_; }
    const World& world() const { return world_; }
    uint64_t hash() const { return world_.hash(); }
    const World* history_at(Tick tick) const;
    Tick oldest_history_tick() const;

    size_t client_count() const;
    size_t session_count() const { return sessions_.size(); }
    std::vector<ServerClientStats> client_stats() const;
    uint64_t total_bytes_sent() const;
    uint64_t total_snapshots() const;
    uint64_t total_full_snapshots() const;
    uint64_t total_resyncs() const;
    size_t max_pending_events() const;
    const std::vector<uint64_t>& tick_durations_us() const { return tick_durations_us_; }

    void stop() { running_ = false; }
    bool running() const { return running_; }

  private:
    struct TransmittedSnapshot {
        Tick tick = 0;
        uint64_t hash = 0;
        std::shared_ptr<const World> world;
    };

    struct SnapshotCacheEntry {
        Tick tick = 0;
        Tick baseline_tick = 0;
        uint8_t stride = 1;
        bool full = false;
        uint64_t hash = 0;
        std::vector<uint8_t> payload;
        std::shared_ptr<const World> client_view;
    };

    struct Session {
        Endpoint endpoint;
        std::unique_ptr<ITransport> transport;
        std::unique_ptr<Connection> connection;
        EntityId entity = 0;
        bool welcomed = false;
        bool active = true;
        uint32_t nonce = 0;

        std::map<Tick, PlayerInput> input_buffer;
        PlayerInput last_input;
        bool has_last_input = false;

        bool baseline_valid = false;
        Tick baseline_tick = 0;
        World baseline_world;
        std::deque<TransmittedSnapshot> transmitted;

        Tick last_acked_tick = 0;
        uint64_t last_ack_us = 0;
        uint8_t fidelity_stride = 1;
        uint64_t last_drop_us = 0;
        bool throttle_snapshots = false;

        uint64_t snapshots_sent = 0;
        uint64_t full_snapshots = 0;
        uint64_t delta_snapshots = 0;
        uint64_t resyncs = 0;
        uint64_t dropped_snapshots = 0;
    };

    void handle_message(Session& session, PacketType type, const uint8_t* payload, size_t length);
    void handle_hello(Session& session, BitReader& reader);
    void handle_input_frame(Session& session, BitReader& reader);
    void handle_ack(Session& session, BitReader& reader);
    void handle_control(Session& session, BitReader& reader);

    void send_welcome(Session& session);
    void send_snapshot(Session& session, bool force_full);
    void send_payload(Session& session, PacketType type, const std::vector<uint8_t>& payload,
                      bool reliable);

    PlayerInput choose_input(Session& session, Tick tick);
    PlayerInput bot_input(EntityId entity, Tick tick) const;
    EntityId allocate_entity();
    void remove_controlled(EntityId entity);

    void run_tick();
    void advance_to(uint64_t now_us);

    ServerConfig config_;
    World world_;
    Tick tick_ = 0;
    uint16_t entity_count_ = 0;
    bool controlled_[kMaxEntities] = {};
    uint64_t now_us_ = 0;
    uint64_t next_tick_us_ = 0;
    bool running_ = true;

    std::deque<std::pair<Tick, World>> history_;
    std::vector<std::unique_ptr<Session>> sessions_;
    std::vector<uint64_t> tick_durations_us_;
    std::vector<SnapshotCacheEntry> snapshot_cache_;
    std::shared_ptr<const World> tick_world_;
};

} // namespace netsync
