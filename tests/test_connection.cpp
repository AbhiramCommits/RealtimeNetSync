#include "tiny_test.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <memory>
#include <set>
#include <vector>

#include "netsync/connection.hpp"
#include "netsync/link.hpp"

using namespace netsync;

namespace {

std::vector<uint8_t> make_id_payload(uint32_t id) {
    return {static_cast<uint8_t>(id >> 24), static_cast<uint8_t>(id >> 16),
            static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id)};
}

uint32_t read_id_payload(const uint8_t* data, size_t length) {
    if (length < 4) {
        return 0;
    }
    return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) | static_cast<uint32_t>(data[3]);
}

struct LinkPair {
    LinkEmulator link;
    std::unique_ptr<ITransport> transport_a;
    std::unique_ptr<ITransport> transport_b;
    std::unique_ptr<Connection> a;
    std::unique_ptr<Connection> b;

    LinkPair(LinkParams params, ConnectionConfig config_a = {}, ConnectionConfig config_b = {})
        : link(params) {
        transport_a = link.make_transport(true);
        transport_b = link.make_transport(false);
        a = std::make_unique<Connection>(transport_a.get(), link.endpoint_b(), config_a, 0);
        b = std::make_unique<Connection>(transport_b.get(), link.endpoint_a(), config_b, 0);
    }
};

} // namespace

TEST_CASE("16-bit sequence comparison and wraparound") {
    CHECK(sequence_greater_than(1, 0));
    CHECK(sequence_greater_than(0, 65535));
    CHECK(sequence_greater_than(65535, 65534));
    CHECK(!sequence_greater_than(65535, 0));
    CHECK(!sequence_greater_than(0, 1));
    CHECK(!sequence_greater_than(42, 42));
    CHECK(!sequence_greater_than(32768, 0));
    CHECK(sequence_greater_than(65535, 32768));

    LinkPair pair(LinkParams{.seed = 7});
    pair.a->on_message = [](PacketType, const uint8_t*, size_t) {};
    uint32_t received = 0;
    pair.b->on_message = [&received](PacketType type, const uint8_t* data, size_t length) {
        if (type == PacketType::Hello && read_id_payload(data, length) != 0) {
            ++received;
        }
    };
    std::set<uint16_t> acked;
    pair.a->on_packet_acked = [&acked](uint16_t sequence) { acked.insert(sequence); };

    for (int i = 0; i < 70000; ++i) {
        pair.a->send(PacketType::Hello, make_id_payload(static_cast<uint32_t>(i + 1)), false);
        pair.link.advance(500);
        pair.b->update(pair.link.now_us());
        pair.b->send(PacketType::Hello, {}, false);
        pair.link.advance(500);
        pair.a->update(pair.link.now_us());
    }
    CHECK_EQ(pair.a->packets_sent(), 70000u);
    CHECK_EQ(received, 70000u);
    CHECK(acked.count(65535) == 1);
    CHECK(acked.size() > 60000);
    CHECK(pair.a->last_sequence() < 5000);
}

TEST_CASE("ack bitfield identifies lost packets under 20 percent loss") {
    LinkParams params;
    params.loss_pct = 20.0;
    params.seed = 12345;
    LinkPair pair(params);
    std::set<uint16_t> received_by_b;
    std::set<uint16_t> lost_at_a;
    std::set<uint16_t> acked_at_a;
    pair.b->on_message = [&received_by_b](PacketType type, const uint8_t* data, size_t length) {
        if (type == PacketType::Hello) {
            const uint32_t id = read_id_payload(data, length);
            received_by_b.insert(static_cast<uint16_t>(id));
        }
    };
    pair.a->on_packet_acked = [&acked_at_a](uint16_t sequence) { acked_at_a.insert(sequence); };
    pair.a->on_packet_lost = [&lost_at_a](uint16_t sequence) { lost_at_a.insert(sequence); };

    std::set<uint16_t> sent;
    for (uint32_t i = 1; i <= 400; ++i) {
        pair.a->send(PacketType::Hello, make_id_payload(i), false);
        sent.insert(static_cast<uint16_t>(i));
        pair.link.advance(2000);
        pair.b->update(pair.link.now_us());
        pair.b->send(PacketType::Hello, {}, false);
        pair.link.advance(2000);
        pair.a->update(pair.link.now_us());
    }
    for (int i = 0; i < 100; ++i) {
        pair.b->send(PacketType::Hello, {}, false);
        pair.link.advance(2000);
        pair.a->update(pair.link.now_us());
    }
    // Let undecided packets age out so every sent packet is either acked or lost.
    for (int i = 0; i < 1300; ++i) {
        pair.b->send(PacketType::Hello, {}, false);
        pair.link.advance(2000);
        pair.a->update(pair.link.now_us());
    }

    const size_t accounted = received_by_b.size() + lost_at_a.size();
    CHECK(accounted + 2 >= sent.size());
    std::cout << "    received=" << received_by_b.size() << " lost_cb=" << lost_at_a.size()
              << " acked_cb=" << acked_at_a.size() << " sent=" << pair.a->packets_sent()
              << " pkts_lost=" << pair.a->packets_lost() << "\n";
    size_t wrong = 0;
    for (uint16_t sequence : received_by_b) {
        if (lost_at_a.count(sequence) != 0) {
            ++wrong;
        }
    }
    CHECK(wrong <= 2);
    CHECK_NEAR(pair.a->loss_rate(), 0.20, 0.08);
    std::cout << "    measured loss: " << (pair.a->loss_rate() * 100.0) << "%\n";
}

TEST_CASE("reliable events arrive exactly once and in order under loss and reorder") {
    LinkParams params;
    params.latency_ms = 20.0;
    params.jitter_ms = 5.0;
    params.loss_pct = 30.0;
    params.reorder_pct = 10.0;
    params.duplicate_pct = 5.0;
    params.seed = 999;
    LinkPair pair(params);

    std::vector<uint32_t> delivered;
    pair.b->on_message = [&delivered](PacketType type, const uint8_t* data, size_t length) {
        if (type == PacketType::Event) {
            delivered.push_back(read_id_payload(data, length));
        }
    };

    uint32_t next_event = 1;
    for (int step = 0; step < 4000; ++step) {
        if (step % 10 == 0 && next_event <= 50) {
            pair.a->send_reliable(make_id_payload(next_event));
            ++next_event;
        }
        pair.b->send(PacketType::Hello, {}, false);
        pair.link.advance(2000);
        pair.a->update(pair.link.now_us());
        pair.b->update(pair.link.now_us());
    }

    CHECK_EQ(delivered.size(), 50u);
    bool ordered = delivered.size() == 50;
    for (size_t i = 0; i < delivered.size(); ++i) {
        if (delivered[i] != i + 1) {
            ordered = false;
        }
    }
    CHECK(ordered);
    CHECK_EQ(pair.a->pending_events(), 0u);
}

TEST_CASE("smoothed RTT converges within 10 percent of emulated latency") {
    LinkParams params;
    params.latency_ms = 40.0;
    params.seed = 3;
    LinkPair pair(params);

    for (int step = 0; step < 2000; ++step) {
        if (step % 5 == 0) {
            pair.a->send(PacketType::Hello, make_id_payload(static_cast<uint32_t>(step)), false);
        }
        pair.b->send(PacketType::Hello, {}, false);
        pair.link.advance(5000);
        pair.a->update(pair.link.now_us());
        pair.b->update(pair.link.now_us());
    }

    std::cout << "    measured RTT: " << pair.a->rtt_ms() << " ms (emulated 80 ms)\n";
    CHECK_NEAR(pair.a->rtt_ms(), 80.0, 8.0);
    CHECK(pair.a->jitter_ms() >= 0.0);
}

TEST_CASE("bandwidth cap is never exceeded over a 10 second virtual run") {
    LinkParams params;
    params.seed = 5;
    LinkPair pair(params, ConnectionConfig{.bandwidth_bytes_per_sec = 20000});
    const std::vector<uint8_t> payload(1200, 0x5A);

    for (int step = 0; step < 2000; ++step) {
        pair.a->send(PacketType::SnapshotDelta, payload, true);
        pair.b->send(PacketType::Hello, {}, false);
        pair.link.advance(5000);
        pair.a->update(pair.link.now_us());
        pair.b->update(pair.link.now_us());
    }

    const uint64_t cap_bytes = 20000ull * 10ull;
    std::cout << "    sent with 20 kB/s cap: " << pair.a->bytes_sent() << " bytes (cap "
              << cap_bytes << "), pacing drops " << pair.a->dropped_by_pacing() << "\n";
    CHECK(pair.a->bytes_sent() <= cap_bytes);
    CHECK(pair.a->dropped_by_pacing() > 0);
}

TEST_CASE("loss and reorder soak over 20000 virtual ticks") {
    LinkParams params;
    params.latency_ms = 30.0;
    params.jitter_ms = 10.0;
    params.loss_pct = 10.0;
    params.reorder_pct = 5.0;
    params.duplicate_pct = 2.0;
    params.seed = 424242;
    LinkPair pair(params);

    std::vector<uint32_t> delivered;
    pair.b->on_message = [&delivered](PacketType type, const uint8_t* data, size_t length) {
        if (type == PacketType::Event) {
            delivered.push_back(read_id_payload(data, length));
        }
    };

    bool pending_bounded = true;
    uint32_t next_event = 1;
    for (int tick = 0; tick < 20000; ++tick) {
        if (tick % 50 == 0) {
            pair.a->send_reliable(make_id_payload(next_event));
            ++next_event;
        }
        if (tick % 10 == 0) {
            pair.a->send(PacketType::Hello, make_id_payload(static_cast<uint32_t>(tick)), false);
        }
        pair.b->send(PacketType::Hello, {}, false);
        pair.link.advance(1000);
        pair.a->update(pair.link.now_us());
        pair.b->update(pair.link.now_us());
        if (pair.a->pending_events() > 64) {
            pending_bounded = false;
        }
    }
    for (int tick = 0; tick < 5000; ++tick) {
        pair.b->send(PacketType::Hello, {}, false);
        pair.link.advance(1000);
        pair.a->update(pair.link.now_us());
        pair.b->update(pair.link.now_us());
    }

    CHECK(pending_bounded);
    CHECK_EQ(delivered.size(), next_event - 1);
    bool ordered = true;
    for (size_t i = 0; i < delivered.size(); ++i) {
        if (delivered[i] != i + 1) {
            ordered = false;
        }
    }
    CHECK(ordered);
    CHECK_EQ(pair.a->pending_events(), 0u);
}

TINY_TEST_MAIN()
