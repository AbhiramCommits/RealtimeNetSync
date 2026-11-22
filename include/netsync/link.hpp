#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "netsync/socket.hpp"

namespace netsync {

struct LinkParams {
    double latency_ms = 0.0;
    double jitter_ms = 0.0;
    double loss_pct = 0.0;
    double reorder_pct = 0.0;
    double duplicate_pct = 0.0;
    size_t mtu = 1400;
    uint64_t seed = 1;
};

// Deterministic, seeded, in-process bidirectional link. Time is virtual: the
// emulator's clock only moves when advance() is called, so tests and benchmarks
// are fast and reproducible. Packets are delivered by recv() once their
// scheduled delivery time is due.
class LinkEmulator {
  public:
    explicit LinkEmulator(LinkParams params = {});

    void advance(uint64_t delta_us);
    uint64_t now_us() const { return now_us_; }

    Endpoint endpoint_a() const { return Endpoint{0x0A000001u, 9000}; }
    Endpoint endpoint_b() const { return Endpoint{0x0A000002u, 9001}; }

    // Side A is normally the server endpoint, side B the client endpoint.
    std::unique_ptr<ITransport> make_transport(bool side_a);

    struct Stats {
        uint64_t packets_sent = 0;
        uint64_t packets_delivered = 0;
        uint64_t packets_dropped = 0;
        uint64_t packets_duplicated = 0;
        uint64_t packets_reordered = 0;
        uint64_t bytes_delivered = 0;
    };

    const Stats& stats() const { return stats_; }
    Stats& stats() { return stats_; }
    const LinkParams& params() const { return params_; }
    void set_params(const LinkParams& params) { params_ = params; }

    bool send_from(bool side_a, const void* data, size_t length);
    bool recv_on(bool side_a, Endpoint& from, void* data, size_t capacity, size_t& received);

  private:
    struct Packet {
        uint64_t deliver_at = 0;
        uint64_t order = 0;
        bool from_a = true;
        std::vector<uint8_t> data;
    };

    void enqueue(bool from_a, const void* data, size_t length);
    uint64_t next_random();
    double uniform01();
    int64_t sample_delay_us();

    LinkParams params_;
    uint64_t now_us_ = 0;
    uint64_t rng_state_ = 1;
    uint64_t order_counter_ = 0;
    std::vector<Packet> a_to_b_;
    std::vector<Packet> b_to_a_;
    Stats stats_;
};

} // namespace netsync
