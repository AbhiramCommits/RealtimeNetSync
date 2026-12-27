#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "netsync/server.hpp"
#include "netsync/socket.hpp"
#include "trace.hpp"

using namespace netsync;

namespace {

volatile std::sig_atomic_t g_running = 1;

void handle_signal(int) { g_running = 0; }

class UdpPeerTransport final : public ITransport {
  public:
    UdpPeerTransport(UdpSocket* socket, Endpoint remote) : socket_(socket), remote_(remote) {}

    bool send(const Endpoint& to, const void* data, size_t length) override {
        (void)to;
        return socket_->send_to(remote_, data, length);
    }

    bool recv(Endpoint& from, void* data, size_t capacity, size_t& received) override {
        if (inbox_.empty()) {
            return false;
        }
        std::vector<uint8_t> packet = std::move(inbox_.front());
        inbox_.pop_front();
        if (packet.size() > capacity) {
            return false;
        }
        std::memcpy(data, packet.data(), packet.size());
        received = packet.size();
        from = remote_;
        return true;
    }

    void push(const uint8_t* data, size_t length) { inbox_.emplace_back(data, data + length); }

  private:
    UdpSocket* socket_;
    Endpoint remote_;
    std::deque<std::vector<uint8_t>> inbox_;
};

struct Options {
    uint16_t port = 40000;
    int tick_rate = 60;
    int max_clients = 32;
    int bandwidth_kbps = 2048;
    double duration = 15.0;
    int entities = 96;
    int seed = 1;
    std::string csv_path;
    std::string trace_path;
    bool help = false;
};

void print_usage() {
    std::printf("Usage: netsync_server [options]\n"
                "  --port <port>             UDP listen port (default 40000)\n"
                "  --tick-rate <hz>          simulation tick rate; must be 60 (default 60)\n"
                "  --max-clients <n>         maximum concurrent clients (default 32)\n"
                "  --bandwidth-kbps <kbps>   per-client downstream cap, 0 = none (default 2048)\n"
                "  --entities <n>            entities in the world (default 96)\n"
                "  --duration <seconds>      run time, 0 = until signal (default 15)\n"
                "  --seed <n>                bot movement seed (default 1)\n"
                "  --csv <path>              write per-second server stats CSV\n"
                "  --trace <path>            write every tick's positions\n"
                "  --help                    show this help\n");
}

bool parse_int(const char* text, int& value) {
    char* end = nullptr;
    const long parsed = std::strtol(text, &end, 10);
    if (end == text || *end != '\0') {
        return false;
    }
    value = static_cast<int>(parsed);
    return true;
}

bool parse_double(const char* text, double& value) {
    char* end = nullptr;
    const double parsed = std::strtod(text, &end);
    if (end == text || *end != '\0') {
        return false;
    }
    value = parsed;
    return true;
}

bool parse_options(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&](const char*& out) {
            if (i + 1 >= argc) {
                return false;
            }
            out = argv[++i];
            return true;
        };
        const char* value = nullptr;
        if (arg == "--help" || arg == "-h") {
            options.help = true;
        } else if (arg == "--port") {
            int port = 0;
            if (!next(value) || !parse_int(value, port) || port < 1 || port > 65535) {
                std::fprintf(stderr, "invalid --port\n");
                return false;
            }
            options.port = static_cast<uint16_t>(port);
        } else if (arg == "--tick-rate") {
            if (!next(value) || !parse_int(value, options.tick_rate)) {
                std::fprintf(stderr, "invalid --tick-rate\n");
                return false;
            }
        } else if (arg == "--max-clients") {
            if (!next(value) || !parse_int(value, options.max_clients)) {
                std::fprintf(stderr, "invalid --max-clients\n");
                return false;
            }
        } else if (arg == "--bandwidth-kbps") {
            if (!next(value) || !parse_int(value, options.bandwidth_kbps)) {
                std::fprintf(stderr, "invalid --bandwidth-kbps\n");
                return false;
            }
        } else if (arg == "--entities") {
            if (!next(value) || !parse_int(value, options.entities)) {
                std::fprintf(stderr, "invalid --entities\n");
                return false;
            }
        } else if (arg == "--seed") {
            if (!next(value) || !parse_int(value, options.seed) || options.seed < 0) {
                std::fprintf(stderr, "invalid --seed\n");
                return false;
            }
        } else if (arg == "--csv" || arg == "--trace") {
            if (!next(value)) {
                std::fprintf(stderr, "invalid %s\n", arg.c_str());
                return false;
            }
            (arg == "--csv" ? options.csv_path : options.trace_path) = value;
        } else if (arg == "--duration") {
            if (!next(value) || !parse_double(value, options.duration)) {
                std::fprintf(stderr, "invalid --duration\n");
                return false;
            }
        } else {
            std::fprintf(stderr, "unknown option: %s\n", arg.c_str());
            return false;
        }
    }
    if (options.tick_rate != 60) {
        std::fprintf(stderr, "--tick-rate must be 60 (the simulation uses a fixed 60 Hz tick)\n");
        return false;
    }
    if (options.max_clients < 1 || options.max_clients > 256 || options.entities < 1 ||
        options.entities > 256 || options.port < 1 || options.bandwidth_kbps < 0 ||
        options.duration < 0.0) {
        std::fprintf(stderr, "option values out of range\n");
        return false;
    }
    return true;
}

uint64_t now_us(const std::chrono::steady_clock::time_point& start) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::steady_clock::now() - start)
                                     .count());
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        print_usage();
        return 2;
    }
    if (options.help) {
        print_usage();
        return 0;
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    UdpSocket socket;
    if (!socket.open() || !socket.set_reuse_address(true)) {
        std::fprintf(stderr, "socket setup failed: %s\n", socket.last_error_string().c_str());
        return 1;
    }
    if (!socket.bind(Endpoint{0, options.port}) || !socket.set_nonblocking(true)) {
        std::fprintf(stderr, "bind failed: %s\n", socket.last_error_string().c_str());
        return 1;
    }

    ServerConfig config;
    config.max_clients = static_cast<uint16_t>(options.max_clients);
    config.entity_count = static_cast<uint16_t>(options.entities);
    config.enable_bots = true;
    config.bandwidth_bytes_per_sec = static_cast<uint32_t>(options.bandwidth_kbps) * 1024u / 8u;
    config.bot_seed = static_cast<uint32_t>(options.seed);
    Server server(config, 0);

    std::ofstream csv;
    if (!options.csv_path.empty()) {
        csv.open(options.csv_path);
        csv << "t_seconds,clients,bytes,snapshots,full,resyncs,dropped,loss_pct,tick_p50_us,"
               "tick_p99_us\n";
    }
    std::ofstream trace;
    if (!options.trace_path.empty()) {
        trace.open(options.trace_path, std::ios::binary);
    }
    if ((!options.csv_path.empty() && !csv) || (!options.trace_path.empty() && !trace)) {
        std::fprintf(stderr, "could not open the CSV or trace path\n");
        return 1;
    }
    Tick traced_tick = 0;

    std::map<Endpoint, UdpPeerTransport*> peers;
    std::vector<uint8_t> buffer(8192);

    const auto start = std::chrono::steady_clock::now();
    uint64_t last_stats_us = 0;
    uint64_t last_bytes = 0;
    uint64_t last_snapshots = 0;

    std::printf("RealtimeNetSync server listening on %s (tick %d Hz, %d entities, "
                "%d kbps/client)\n",
                UdpSocket::format_endpoint(Endpoint{0, options.port}).c_str(), options.tick_rate,
                options.entities, options.bandwidth_kbps);
    std::fflush(stdout);

    while (g_running != 0) {
        const uint64_t now = now_us(start);
        if (options.duration > 0.0 &&
            now >= static_cast<uint64_t>(options.duration * 1'000'000.0)) {
            break;
        }

        for (;;) {
            Endpoint from;
            size_t received = 0;
            const RecvResult result =
                socket.recv_from(from, buffer.data(), buffer.size(), received);
            if (result != RecvResult::Data) {
                break;
            }
            auto it = peers.find(from);
            if (it == peers.end()) {
                auto transport = std::make_unique<UdpPeerTransport>(&socket, from);
                UdpPeerTransport* raw = transport.get();
                if (server.accept_transport(from, std::move(transport), now)) {
                    peers[from] = raw;
                } else {
                    continue;
                }
                it = peers.find(from);
            }
            it->second->push(buffer.data(), received);
        }

        server.update(now);
        if (trace.is_open()) {
            while (traced_tick < server.tick()) {
                ++traced_tick;
                if (const World* world = server.history_at(traced_tick)) {
                    write_trace(trace, traced_tick, 0, *world);
                }
            }
        }

        if (now - last_stats_us >= 1'000'000) {
            last_stats_us = now;
            const uint64_t bytes = server.total_bytes_sent();
            const uint64_t snapshots = server.total_snapshots();
            const double seconds = 1.0;
            const double kbps = static_cast<double>(bytes - last_bytes) * 8.0 / 1024.0 / seconds;
            std::printf("[t=%5.1fs] tick=%u clients=%zu bytes/s=%llu (%.1f kbps) "
                        "snapshots/s=%llu full=%llu delta=%llu resyncs=%llu\n",
                        static_cast<double>(now) / 1'000'000.0, server.tick(),
                        server.client_count(), static_cast<unsigned long long>(bytes - last_bytes),
                        kbps, static_cast<unsigned long long>(snapshots - last_snapshots),
                        static_cast<unsigned long long>(server.total_full_snapshots()),
                        static_cast<unsigned long long>(snapshots - server.total_full_snapshots()),
                        static_cast<unsigned long long>(server.total_resyncs()));
            std::fflush(stdout);
            if (csv.is_open()) {
                uint64_t dropped = 0;
                double loss = 0.0;
                for (const auto& stats : server.client_stats()) {
                    dropped += stats.dropped_snapshots;
                    loss += stats.loss_rate;
                }
                std::vector<uint64_t> ticks = server.tick_durations_us();
                std::sort(ticks.begin(), ticks.end());
                const size_t clients = std::max<size_t>(1, server.client_count());
                csv << static_cast<double>(now) / 1'000'000.0 << ',' << server.client_count()
                    << ',' << bytes << ',' << snapshots << ',' << server.total_full_snapshots()
                    << ',' << server.total_resyncs() << ',' << dropped << ','
                    << loss * 100.0 / static_cast<double>(clients) << ','
                    << (ticks.empty() ? 0 : ticks[ticks.size() / 2]) << ','
                    << (ticks.empty() ? 0 : ticks[ticks.size() * 99 / 100]) << "\n";
                csv.flush();
            }
            last_bytes = bytes;
            last_snapshots = snapshots;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const uint64_t elapsed = now_us(start);
    std::printf(
        "\nserver summary: ticks=%u clients=%zu snapshots=%llu full=%llu delta=%llu "
        "resyncs=%llu bytes=%llu hash=0x%016llx uptime=%.2fs\n",
        server.tick(), server.client_count(),
        static_cast<unsigned long long>(server.total_snapshots()),
        static_cast<unsigned long long>(server.total_full_snapshots()),
        static_cast<unsigned long long>(server.total_snapshots() - server.total_full_snapshots()),
        static_cast<unsigned long long>(server.total_resyncs()),
        static_cast<unsigned long long>(server.total_bytes_sent()),
        static_cast<unsigned long long>(server.hash()), static_cast<double>(elapsed) / 1'000'000.0);
    return 0;
}
