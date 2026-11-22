#include "netsync/link.hpp"

#include <algorithm>
#include <cstring>

namespace netsync {
namespace {

class LinkTransport final : public ITransport {
  public:
    LinkTransport(LinkEmulator* link, bool side_a) : link_(link), side_a_(side_a) {}

    bool send(const Endpoint& to, const void* data, size_t length) override {
        (void)to;
        return link_->send_from(side_a_, data, length);
    }

    bool recv(Endpoint& from, void* data, size_t capacity, size_t& received) override {
        return link_->recv_on(side_a_, from, data, capacity, received);
    }

  private:
    LinkEmulator* link_;
    bool side_a_;
};

} // namespace

LinkEmulator::LinkEmulator(LinkParams params) : params_(params), rng_state_(params.seed) {
    if (rng_state_ == 0) {
        rng_state_ = 1;
    }
    if (params_.mtu == 0) {
        params_.mtu = 1400;
    }
}

uint64_t LinkEmulator::next_random() {
    uint64_t z = (rng_state_ += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

double LinkEmulator::uniform01() {
    return static_cast<double>(next_random() >> 11) * (1.0 / 9007199254740992.0);
}

int64_t LinkEmulator::sample_delay_us() {
    const int64_t base_us = static_cast<int64_t>(params_.latency_ms * 1000.0);
    int64_t jitter_us = 0;
    if (params_.jitter_ms > 0.0) {
        const double offset = (uniform01() * 2.0 - 1.0) * params_.jitter_ms;
        jitter_us = static_cast<int64_t>(offset * 1000.0);
    }
    int64_t reorder_us = 0;
    if (params_.reorder_pct > 0.0 && uniform01() * 100.0 < params_.reorder_pct) {
        reorder_us = static_cast<int64_t>((1.0 + uniform01() * 19.0) * 1000.0);
        ++stats_.packets_reordered;
    }
    const int64_t total = base_us + jitter_us + reorder_us;
    return total < 0 ? 0 : total;
}

bool LinkEmulator::send_from(bool side_a, const void* data, size_t length) {
    ++stats_.packets_sent;
    if (length > params_.mtu) {
        ++stats_.packets_dropped;
        return false;
    }
    if (params_.loss_pct > 0.0 && uniform01() * 100.0 < params_.loss_pct) {
        ++stats_.packets_dropped;
        // The datagram was accepted by the network and lost in transit; the
        // sender must still count it as sent.
        return true;
    }
    enqueue(side_a, data, length);
    return true;
}

void LinkEmulator::enqueue(bool from_a, const void* data, size_t length) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    const int64_t delay_us = sample_delay_us();
    std::vector<Packet>& queue = from_a ? a_to_b_ : b_to_a_;

    Packet packet;
    packet.deliver_at = now_us_ + static_cast<uint64_t>(delay_us);
    packet.order = order_counter_++;
    packet.from_a = from_a;
    packet.data.assign(bytes, bytes + length);
    queue.push_back(std::move(packet));

    if (params_.duplicate_pct > 0.0 && uniform01() * 100.0 < params_.duplicate_pct) {
        ++stats_.packets_duplicated;
        Packet copy = queue.back();
        copy.order = order_counter_++;
        copy.deliver_at = now_us_ + static_cast<uint64_t>(delay_us) + 1000;
        queue.push_back(std::move(copy));
    }
}

bool LinkEmulator::recv_on(bool side_a, Endpoint& from, void* data, size_t capacity,
                           size_t& received) {
    std::vector<Packet>& queue = side_a ? b_to_a_ : a_to_b_;
    size_t best = queue.size();
    uint64_t best_time = 0;
    uint64_t best_order = 0;
    for (size_t i = 0; i < queue.size(); ++i) {
        const Packet& packet = queue[i];
        if (packet.deliver_at > now_us_) {
            continue;
        }
        if (best == queue.size() || packet.deliver_at < best_time ||
            (packet.deliver_at == best_time && packet.order < best_order)) {
            best = i;
            best_time = packet.deliver_at;
            best_order = packet.order;
        }
    }
    if (best == queue.size()) {
        return false;
    }
    Packet packet = std::move(queue[best]);
    queue.erase(queue.begin() + static_cast<std::ptrdiff_t>(best));
    if (packet.data.size() > capacity) {
        ++stats_.packets_dropped;
        return false;
    }
    std::memcpy(data, packet.data.data(), packet.data.size());
    received = packet.data.size();
    from = packet.from_a ? endpoint_a() : endpoint_b();
    ++stats_.packets_delivered;
    stats_.bytes_delivered += received;
    return true;
}

void LinkEmulator::advance(uint64_t delta_us) { now_us_ += delta_us; }

std::unique_ptr<ITransport> LinkEmulator::make_transport(bool side_a) {
    return std::unique_ptr<ITransport>(new LinkTransport(this, side_a));
}

} // namespace netsync
