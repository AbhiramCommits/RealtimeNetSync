#include "netsync/connection.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace netsync {
namespace {

constexpr size_t kHeaderBytes = 10;
constexpr size_t kMaxDatagram = 8192;
constexpr size_t kSentHistory = 512;
constexpr size_t kLossWindow = 256;
constexpr size_t kReceiveBufferCap = 4096;
constexpr uint64_t kSentExpiryUs = 2'000'000;

void push_loss_sample(std::deque<bool>& window, bool lost) {
    window.push_back(lost);
    while (window.size() > kLossWindow) {
        window.pop_front();
    }
}

} // namespace

bool sequence_greater_than(uint16_t a, uint16_t b) {
    return a != b && static_cast<uint16_t>(a - b) < 0x8000u;
}

Connection::Connection(ITransport* transport, Endpoint remote, ConnectionConfig config,
                       uint64_t now_us)
    : transport_(transport), remote_(remote), config_(config), now_us_(now_us),
      last_received_us_(now_us), last_refill_us_(now_us), token_capacity_(0.0) {
    set_bandwidth_limit(config_.bandwidth_bytes_per_sec);
    last_refill_us_ = now_us;
}

void Connection::set_bandwidth_limit(uint32_t bytes_per_sec) {
    config_.bandwidth_bytes_per_sec = bytes_per_sec;
    tokens_ = 0.0;
    token_capacity_ = 0.0;
    if (bytes_per_sec > 0) {
        token_capacity_ = std::max<double>(4096.0, static_cast<double>(bytes_per_sec) / 10.0);
    }
}

void Connection::refill_tokens(uint64_t now_us) {
    if (config_.bandwidth_bytes_per_sec == 0) {
        return;
    }
    if (now_us <= last_refill_us_) {
        return;
    }
    const uint64_t elapsed = now_us - last_refill_us_;
    tokens_ += static_cast<double>(elapsed) * static_cast<double>(config_.bandwidth_bytes_per_sec) /
               1'000'000.0;
    tokens_ = std::min(tokens_, token_capacity_);
    last_refill_us_ = now_us;
}

bool Connection::consume_tokens(size_t bytes, bool droppable) {
    if (config_.bandwidth_bytes_per_sec == 0) {
        return true;
    }
    refill_tokens(now_us_);
    if (tokens_ >= static_cast<double>(bytes)) {
        tokens_ -= static_cast<double>(bytes);
        return true;
    }
    if (droppable) {
        ++dropped_by_pacing_;
    }
    return false;
}

bool Connection::transmit(PacketType type, const uint8_t* payload, size_t length, bool droppable,
                          uint32_t reliable_id) {
    if (length > kMaxDatagram - kHeaderBytes) {
        return false;
    }
    const size_t total = kHeaderBytes + length;
    if (!consume_tokens(total, droppable)) {
        return false;
    }

    const uint16_t sequence = next_sequence_;
    ++next_sequence_;
    if (next_sequence_ == 0) {
        next_sequence_ = 1;
    }

    PacketHeader header;
    header.type = type;
    header.sequence = sequence;
    header.ack = receive_latest_;
    header.ack_bitfield = receive_bitfield_;

    BitWriter header_writer(kHeaderBytes);
    write_packet_header(header_writer, header);
    header_writer.align();

    std::vector<uint8_t> wire(kHeaderBytes + length);
    std::memcpy(wire.data(), header_writer.data().data(), kHeaderBytes);
    if (length > 0) {
        std::memcpy(wire.data() + kHeaderBytes, payload, length);
    }

    const size_t wire_size = wire.size();
    if (!transport_->send(remote_, wire.data(), wire_size)) {
        tokens_ += static_cast<double>(total);
        return false;
    }

    SentPacket sent;
    sent.sequence = sequence;
    sent.sent_us = now_us_;
    sent.bytes = wire_size;
    sent.reliable_id = reliable_id;
    sent_packets_.push_back(sent);
    while (sent_packets_.size() > kSentHistory) {
        SentPacket& oldest = sent_packets_.front();
        if (!oldest.acked && !oldest.lost) {
            mark_lost(oldest);
        }
        sent_packets_.pop_front();
    }

    ++packets_sent_;
    bytes_sent_ += wire_size;
    return true;
}

bool Connection::send(PacketType type, const std::vector<uint8_t>& payload, bool droppable) {
    if (type == PacketType::Event) {
        return false;
    }
    return transmit(type, payload.data(), payload.size(), droppable, 0);
}

bool Connection::send_reliable(const std::vector<uint8_t>& payload) {
    if (pending_events_.size() >= config_.max_pending_events) {
        return false;
    }
    PendingEvent event;
    event.id = next_event_id_++;
    event.payload = payload;
    pending_events_.push_back(std::move(event));
    transmit_pending_event(pending_events_.back());
    return true;
}

bool Connection::transmit_pending_event(PendingEvent& event) {
    std::vector<uint8_t> wire(4 + event.payload.size());
    wire[0] = static_cast<uint8_t>((event.id >> 24) & 0xFFu);
    wire[1] = static_cast<uint8_t>((event.id >> 16) & 0xFFu);
    wire[2] = static_cast<uint8_t>((event.id >> 8) & 0xFFu);
    wire[3] = static_cast<uint8_t>(event.id & 0xFFu);
    if (!event.payload.empty()) {
        std::memcpy(wire.data() + 4, event.payload.data(), event.payload.size());
    }
    if (!transmit(PacketType::Event, wire.data(), wire.size(), false, event.id)) {
        return false;
    }
    event.last_sent_us = now_us_;
    event.sent_once = true;
    return true;
}

void Connection::mark_acked(SentPacket& packet, uint64_t now_us) {
    packet.acked = true;
    push_loss_sample(loss_window_, false);

    const double sample_ms = static_cast<double>(now_us - packet.sent_us) / 1000.0;
    if (srtt_initialized_ == 0) {
        smoothed_rtt_ms_ = sample_ms;
        jitter_ms_ = sample_ms * 0.5;
        srtt_initialized_ = 1;
    } else {
        const double deviation = std::fabs(smoothed_rtt_ms_ - sample_ms);
        jitter_ms_ = 0.75 * jitter_ms_ + 0.25 * deviation;
        smoothed_rtt_ms_ = 0.875 * smoothed_rtt_ms_ + 0.125 * sample_ms;
    }

    if (packet.reliable_id != 0) {
        for (auto& event : pending_events_) {
            if (event.id == packet.reliable_id) {
                event.acked = true;
            }
        }
    }
    if (on_packet_acked) {
        on_packet_acked(packet.sequence);
    }
}

void Connection::mark_lost(SentPacket& packet) {
    packet.lost = true;
    ++packets_lost_;
    push_loss_sample(loss_window_, true);
    if (on_packet_lost) {
        on_packet_lost(packet.sequence);
    }
}

void Connection::process_ack(uint16_t ack, uint32_t bitfield, uint64_t now_us) {
    if (ack == 0) {
        return;
    }
    for (auto& packet : sent_packets_) {
        if (packet.acked || packet.lost) {
            continue;
        }
        const uint16_t diff = static_cast<uint16_t>(ack - packet.sequence);
        if (diff == 0) {
            mark_acked(packet, now_us);
        } else if (diff <= 32) {
            // The peer's window says "not received yet". With reordering this
            // packet may still be in flight, so keep it pending; it becomes lost
            // only when the window slides past it or it expires.
            if ((bitfield >> (diff - 1)) & 1u) {
                mark_acked(packet, now_us);
            }
        } else if (sequence_greater_than(ack, packet.sequence)) {
            mark_lost(packet);
        }
    }
}

void Connection::update_receive_sequence(uint16_t sequence) {
    if (!received_any_) {
        received_any_ = true;
        receive_latest_ = sequence;
        receive_bitfield_ = 0;
        return;
    }
    if (sequence == receive_latest_) {
        return;
    }
    if (sequence_greater_than(sequence, receive_latest_)) {
        const uint16_t shift = static_cast<uint16_t>(sequence - receive_latest_);
        if (shift >= 32) {
            receive_bitfield_ = 0;
        } else {
            receive_bitfield_ = (receive_bitfield_ << shift) | (1u << (shift - 1));
        }
        receive_latest_ = sequence;
    } else {
        const uint16_t behind = static_cast<uint16_t>(receive_latest_ - sequence);
        if (behind <= 32) {
            receive_bitfield_ |= 1u << (behind - 1);
        }
    }
}

void Connection::receive_reliable(const uint8_t* payload, size_t length) {
    if (length < 4) {
        return;
    }
    const uint32_t id =
        (static_cast<uint32_t>(payload[0]) << 24) | (static_cast<uint32_t>(payload[1]) << 16) |
        (static_cast<uint32_t>(payload[2]) << 8) | static_cast<uint32_t>(payload[3]);
    if (id == 0 || id < next_expected_event_) {
        return;
    }
    if (id == next_expected_event_) {
        if (on_message) {
            on_message(PacketType::Event, payload + 4, length - 4);
        }
        ++next_expected_event_;
        deliver_buffered();
        return;
    }
    if (buffered_events_.size() < kReceiveBufferCap) {
        buffered_events_.emplace(id, std::vector<uint8_t>(payload + 4, payload + length));
    }
}

void Connection::deliver_buffered() {
    for (;;) {
        auto it = buffered_events_.find(next_expected_event_);
        if (it == buffered_events_.end()) {
            return;
        }
        if (on_message) {
            on_message(PacketType::Event, it->second.data(), it->second.size());
        }
        buffered_events_.erase(it);
        ++next_expected_event_;
    }
}

void Connection::dispatch(PacketType type, const uint8_t* payload, size_t length) {
    if (type == PacketType::Event) {
        receive_reliable(payload, length);
        return;
    }
    if (on_message) {
        on_message(type, payload, length);
    }
}

void Connection::retransmit_pending(uint64_t now_us) {
    const uint64_t retransmit_us = static_cast<uint64_t>(config_.retransmit_ms) * 1000;
    for (auto& event : pending_events_) {
        if (event.acked) {
            continue;
        }
        if (!event.sent_once || now_us - event.last_sent_us >= retransmit_us) {
            transmit_pending_event(event);
        }
    }
    pending_events_.erase(std::remove_if(pending_events_.begin(), pending_events_.end(),
                                         [](const PendingEvent& event) { return event.acked; }),
                          pending_events_.end());
}

void Connection::expire_sent(uint64_t now_us) {
    for (auto& packet : sent_packets_) {
        if (!packet.acked && !packet.lost && now_us - packet.sent_us > kSentExpiryUs) {
            mark_lost(packet);
        }
    }
}

void Connection::update(uint64_t now_us) {
    now_us_ = now_us;
    refill_tokens(now_us);

    uint8_t buffer[kMaxDatagram];
    for (int iteration = 0; iteration < 512; ++iteration) {
        Endpoint from;
        size_t length = 0;
        if (!transport_->recv(from, buffer, sizeof(buffer), length)) {
            break;
        }
        if (from != remote_ || length < kHeaderBytes) {
            continue;
        }
        BitReader reader(buffer, length);
        PacketHeader header;
        if (!read_packet_header(reader, header)) {
            continue;
        }
        reader.align();
        if (!reader.ok()) {
            continue;
        }
        ++packets_received_;
        bytes_received_ += length;
        last_received_us_ = now_us;
        received_any_ = true;

        process_ack(header.ack, header.ack_bitfield, now_us);
        update_receive_sequence(header.sequence);
        dispatch(header.type, buffer + kHeaderBytes, length - kHeaderBytes);
    }

    expire_sent(now_us);
    retransmit_pending(now_us);
}

bool Connection::timed_out(uint64_t now_us) const {
    return now_us - last_received_us_ > static_cast<uint64_t>(config_.timeout_ms) * 1000;
}

double Connection::loss_rate() const {
    if (loss_window_.empty()) {
        return 0.0;
    }
    size_t lost = 0;
    for (bool sample : loss_window_) {
        if (sample) {
            ++lost;
        }
    }
    return static_cast<double>(lost) / static_cast<double>(loss_window_.size());
}

} // namespace netsync
