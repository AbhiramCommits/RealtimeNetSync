#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <vector>

#include "netsync/protocol.hpp"
#include "netsync/socket.hpp"

namespace netsync {

// Correct 16-bit serial-number comparison: true when `a` is newer than `b`
// across the 65535 -> 0 wrap.
bool sequence_greater_than(uint16_t a, uint16_t b);

struct ConnectionConfig {
    uint32_t timeout_ms = 5000;
    // 0 disables pacing.
    uint32_t bandwidth_bytes_per_sec = 0;
    uint32_t retransmit_ms = 100;
    size_t max_pending_events = 1024;
};

// Event-driven, packet-oriented endpoint with ack-based reliability. The
// application supplies already-encoded payloads; Connection stamps the packet
// header (sequence, ack, ack bitfield), applies pacing, and resends reliable
// Event messages until they are acknowledged.
class Connection {
  public:
    using MessageCallback = std::function<void(PacketType, const uint8_t*, size_t)>;
    using PacketCallback = std::function<void(uint16_t)>;

    Connection(ITransport* transport, Endpoint remote, ConnectionConfig config, uint64_t now_us);

    // Unreliable packet. `droppable` packets are discarded instead of queued
    // when the bandwidth token bucket is empty.
    bool send(PacketType type, const std::vector<uint8_t>& payload, bool droppable);

    // Reliable-ordered channel. Only Event messages are accepted. Returns false
    // when the pending queue is full.
    bool send_reliable(const std::vector<uint8_t>& payload);

    void update(uint64_t now_us);

    bool timed_out(uint64_t now_us) const;
    void reset_timeout(uint64_t now_us) { last_received_us_ = now_us; }

    double rtt_ms() const { return smoothed_rtt_ms_; }
    double jitter_ms() const { return jitter_ms_; }
    double loss_rate() const;
    uint64_t bytes_sent() const { return bytes_sent_; }
    uint64_t bytes_received() const { return bytes_received_; }
    uint64_t packets_sent() const { return packets_sent_; }
    uint64_t packets_received() const { return packets_received_; }
    uint64_t packets_lost() const { return packets_lost_; }
    uint64_t dropped_by_pacing() const { return dropped_by_pacing_; }
    size_t pending_events() const { return pending_events_.size(); }
    size_t buffered_events() const { return buffered_events_.size(); }
    uint16_t last_sequence() const { return next_sequence_ == 1 ? 65535 : next_sequence_ - 1; }
    uint16_t next_sequence() const { return next_sequence_; }
    const Endpoint& remote() const { return remote_; }
    void set_bandwidth_limit(uint32_t bytes_per_sec);
    uint32_t bandwidth_limit() const { return config_.bandwidth_bytes_per_sec; }

    std::function<void(uint16_t)> on_packet_acked;
    std::function<void(uint16_t)> on_packet_lost;
    MessageCallback on_message;

  private:
    struct SentPacket {
        uint16_t sequence = 0;
        uint64_t sent_us = 0;
        size_t bytes = 0;
        bool acked = false;
        bool lost = false;
        uint32_t reliable_id = 0;
    };

    struct PendingEvent {
        uint32_t id = 0;
        std::vector<uint8_t> payload;
        uint64_t last_sent_us = 0;
        bool sent_once = false;
        bool acked = false;
    };

    void refill_tokens(uint64_t now_us);
    bool consume_tokens(size_t bytes, bool droppable);
    bool transmit(PacketType type, const uint8_t* payload, size_t length, bool droppable,
                  uint32_t reliable_id);
    bool transmit_pending_event(PendingEvent& event);
    void process_ack(uint16_t ack, uint32_t bitfield, uint64_t now_us);
    void mark_acked(SentPacket& packet, uint64_t now_us);
    void mark_lost(SentPacket& packet);
    void update_receive_sequence(uint16_t sequence);
    void dispatch(PacketType type, const uint8_t* payload, size_t length);
    void receive_reliable(const uint8_t* payload, size_t length);
    void deliver_buffered();
    void retransmit_pending(uint64_t now_us);
    void expire_sent(uint64_t now_us);

    ITransport* transport_;
    Endpoint remote_;
    ConnectionConfig config_;

    uint16_t next_sequence_ = 1;
    uint16_t receive_latest_ = 0;
    uint32_t receive_bitfield_ = 0;
    bool received_any_ = false;

    uint64_t now_us_ = 0;
    uint64_t last_received_us_ = 0;
    uint64_t last_refill_us_ = 0;

    std::deque<SentPacket> sent_packets_;
    std::deque<bool> loss_window_;
    std::map<uint32_t, std::vector<uint8_t>> buffered_events_;
    std::deque<PendingEvent> pending_events_;
    uint32_t next_event_id_ = 1;
    uint32_t next_expected_event_ = 1;

    double smoothed_rtt_ms_ = 0.0;
    double jitter_ms_ = 0.0;
    uint64_t srtt_initialized_ = 0;

    double tokens_ = 0.0;
    double token_capacity_ = 0.0;

    uint64_t bytes_sent_ = 0;
    uint64_t bytes_received_ = 0;
    uint64_t packets_sent_ = 0;
    uint64_t packets_received_ = 0;
    uint64_t packets_lost_ = 0;
    uint64_t dropped_by_pacing_ = 0;
};

} // namespace netsync
