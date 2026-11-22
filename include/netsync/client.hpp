#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include "netsync/connection.hpp"
#include "netsync/protocol.hpp"
#include "netsync/snapshot_buffer.hpp"
#include "netsync/socket.hpp"
#include "netsync/types.hpp"

namespace netsync {

struct ClientConfig {
    uint16_t interp_ms = 100;
    bool prediction = true;
    uint16_t prediction_lead_ticks = 12;
    float correction_threshold = 0.05f;
    uint32_t max_extrapolation_ms = 250;
    uint32_t resync_desync_ticks = 30;
    uint16_t tick_rate = kTickRate;
};

// Predicting client: applies local input immediately, reconciles against
// authoritative snapshots, and renders remote entities with interpolation.
class Client {
  public:
    Client(ITransport* transport, Endpoint server, const ClientConfig& config, uint64_t now_us);
    ~Client();

    void update(uint64_t now_us);

    bool joined() const { return joined_; }
    bool has_world() const { return has_world_; }
    EntityId entity_id() const { return entity_id_; }
    Tick next_tick() const { return tick_; }
    Tick latest_snapshot_tick() const { return latest_tick_; }
    const World& latest_snapshot() const;
    const World& predicted_world() const { return predicted_world_; }
    const SnapshotBuffer& snapshots() const { return snapshots_; }

    bool predicted_state_at(Tick tick, EntityState& out) const;
    uint64_t predicted_hash_at(Tick tick) const;
    bool local_state(EntityState& out) const;

    // Estimated authoritative server tick and the delayed tick the client
    // renders remote entities at.
    double estimated_server_tick() const;
    Tick render_tick() const;
    World render_world() const;
    bool remote_world_at(Tick tick, World& out) const;

    uint32_t snapshots_received() const { return snapshots_received_; }
    uint32_t full_snapshots_received() const { return full_snapshots_received_; }
    uint32_t delta_snapshots_received() const { return delta_snapshots_received_; }
    uint32_t corrections() const { return corrections_; }
    double total_correction() const { return total_correction_; }
    double max_correction() const { return max_correction_; }
    uint32_t resyncs() const { return resyncs_; }
    uint32_t resync_reason_baseline() const { return resync_reason_baseline_; }
    uint32_t resync_reason_decode() const { return resync_reason_decode_; }
    uint32_t resync_reason_hash() const { return resync_reason_hash_; }
    uint32_t resync_reason_gap() const { return resync_reason_gap_; }
    uint32_t desync_streak() const { return desync_streak_; }

    double rtt_ms() const { return connection_.rtt_ms(); }
    double loss_rate() const { return connection_.loss_rate(); }
    uint64_t bytes_received() const { return connection_.bytes_received(); }
    uint64_t bytes_sent() const { return connection_.bytes_sent(); }
    size_t pending_events() const { return connection_.pending_events(); }
    uint64_t packets_received() const { return connection_.packets_received(); }
    const std::string& last_event() const { return last_event_; }

    void send_chat(const std::string& text);

  private:
    struct PredictedFrame {
        Tick tick = 0;
        PlayerInput input;
        EntityState local;
        uint64_t world_hash = 0;
        bool input_valid = false;
        bool state_valid = false;
    };

    void send_hello();
    void send_ack(Tick tick, uint64_t hash);
    void send_input_frame(Tick newest_tick);
    void request_resync(int reason);

    void handle_message(PacketType type, const uint8_t* payload, size_t length);
    void handle_welcome(BitReader& reader);
    void handle_snapshot_full(BitReader& reader);
    void handle_snapshot_delta(BitReader& reader);
    void handle_control(BitReader& reader);
    void handle_event(BitReader& reader);
    void apply_snapshot(Tick tick, const World& world, uint64_t hash, bool full);

    void catch_up();
    void simulate_tick();
    PlayerInput make_input(Tick tick) const;
    void reconcile(Tick tick, const World& authoritative);
    void rebase_and_replay(Tick tick, const World& authoritative);

    PredictedFrame* frame_at(Tick tick);
    const PredictedFrame* frame_at(Tick tick) const;
    PredictedFrame& frame_slot(Tick tick);
    PlayerInput input_at(Tick tick) const;
    uint64_t current_hash_at(Tick tick) const;

    Connection connection_;
    ClientConfig config_;
    SnapshotBuffer snapshots_{64};
    std::array<PredictedFrame, 256> frames_{};
    World predicted_world_;

    bool joined_ = false;
    bool has_world_ = false;
    bool has_snapshot_ = false;
    bool awaiting_full_ = false;
    EntityId entity_id_ = 0;
    uint32_t nonce_ = 0;
    uint32_t hello_count_ = 0;

    Tick tick_ = 0;
    Tick latest_tick_ = 0;
    uint64_t now_us_ = 0;
    uint64_t latest_received_us_ = 0;
    uint64_t last_hello_us_ = 0;
    uint64_t last_resync_us_ = 0;
    double server_offset_ticks_ = 0.0;
    bool offset_initialized_ = false;

    uint32_t snapshots_received_ = 0;
    uint32_t full_snapshots_received_ = 0;
    uint32_t delta_snapshots_received_ = 0;
    uint32_t corrections_ = 0;
    double total_correction_ = 0.0;
    double max_correction_ = 0.0;
    uint32_t resyncs_ = 0;
    uint32_t resync_reason_baseline_ = 0;
    uint32_t resync_reason_decode_ = 0;
    uint32_t resync_reason_hash_ = 0;
    uint32_t resync_reason_gap_ = 0;
    uint32_t desync_streak_ = 0;
    std::string last_event_;
};

} // namespace netsync
