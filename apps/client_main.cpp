#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "netsync/client.hpp"
#include "netsync/socket.hpp"
#include "trace.hpp"

using namespace netsync;

namespace {

volatile std::sig_atomic_t g_running = 1;

void handle_signal(int) { g_running = 0; }

class UdpClientTransport final : public ITransport {
  public:
    UdpClientTransport(UdpSocket* socket, Endpoint remote) : socket_(socket), remote_(remote) {}

    bool send(const Endpoint& to, const void* data, size_t length) override {
        (void)to;
        return socket_->send_to(remote_, data, length);
    }

    bool recv(Endpoint& from, void* data, size_t capacity, size_t& received) override {
        for (int attempt = 0; attempt < 32; ++attempt) {
            Endpoint source;
            const RecvResult result = socket_->recv_from(source, data, capacity, received);
            if (result == RecvResult::WouldBlock || result == RecvResult::Error) {
                return false;
            }
            if (source == remote_) {
                from = source;
                return true;
            }
        }
        return false;
    }

  private:
    UdpSocket* socket_;
    Endpoint remote_;
};

struct Options {
    std::string host = "127.0.0.1";
    uint16_t port = 40000;
    int interp_ms = 100;
    bool predict = true;
    double duration = 10.0;
    std::string csv_path;
    std::string trace_path;
    bool help = false;
};

void print_usage() {
    std::printf(
        "Usage: netsync_client [options]\n"
        "  --host <ipv4|localhost>   server address (default 127.0.0.1)\n"
        "  --port <port>             server UDP port (default 40000)\n"
        "  --interp-ms <ms>          remote interpolation delay, 0 disables it (default 100)\n"
        "  --predict <on|off>        client-side prediction (default on)\n"
        "  --duration <seconds>      run time (default 10)\n"
        "  --csv <path>              write per-second client stats CSV\n"
        "  --trace <path>            write rendered positions, 20 times a second\n"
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
        } else if (arg == "--host") {
            if (!next(value)) {
                std::fprintf(stderr, "invalid --host\n");
                return false;
            }
            options.host = value;
        } else if (arg == "--port") {
            int port = 0;
            if (!next(value) || !parse_int(value, port) || port < 1 || port > 65535) {
                std::fprintf(stderr, "invalid --port\n");
                return false;
            }
            options.port = static_cast<uint16_t>(port);
        } else if (arg == "--interp-ms") {
            if (!next(value) || !parse_int(value, options.interp_ms)) {
                std::fprintf(stderr, "invalid --interp-ms\n");
                return false;
            }
        } else if (arg == "--predict") {
            if (!next(value)) {
                std::fprintf(stderr, "invalid --predict\n");
                return false;
            }
            const std::string text = value;
            if (text == "on") {
                options.predict = true;
            } else if (text == "off") {
                options.predict = false;
            } else {
                std::fprintf(stderr, "--predict must be on or off\n");
                return false;
            }
        } else if (arg == "--duration") {
            if (!next(value) || !parse_double(value, options.duration)) {
                std::fprintf(stderr, "invalid --duration\n");
                return false;
            }
        } else if (arg == "--csv") {
            if (!next(value)) {
                std::fprintf(stderr, "invalid --csv\n");
                return false;
            }
            options.csv_path = value;
        } else if (arg == "--trace") {
            if (!next(value)) {
                std::fprintf(stderr, "invalid --trace\n");
                return false;
            }
            options.trace_path = value;
        } else {
            std::fprintf(stderr, "unknown option: %s\n", arg.c_str());
            return false;
        }
    }
    if (options.interp_ms < 0 || options.interp_ms > 1000 || options.duration <= 0.0) {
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

    uint32_t address = 0;
    if (options.host == "localhost") {
        address = 0x7F000001u;
    } else if (!UdpSocket::parse_ipv4(options.host, address)) {
        std::fprintf(stderr, "invalid IPv4 address: %s\n", options.host.c_str());
        return 2;
    }
    const Endpoint server_endpoint{address, options.port};

    UdpSocket socket;
    if (!socket.open() || !socket.bind(Endpoint{0, 0}) || !socket.set_nonblocking(true)) {
        std::fprintf(stderr, "socket setup failed: %s\n", socket.last_error_string().c_str());
        return 1;
    }
    UdpClientTransport transport(&socket, server_endpoint);

    ClientConfig config;
    config.interp_ms = static_cast<uint16_t>(options.interp_ms);
    config.prediction = options.predict;
    Client client(&transport, server_endpoint, config, 0);

    std::ofstream csv;
    if (!options.csv_path.empty()) {
        csv.open(options.csv_path);
        if (!csv) {
            std::fprintf(stderr, "could not open CSV path: %s\n", options.csv_path.c_str());
            return 1;
        }
        csv << "t_seconds,joined,entity,rtt_ms,corrections,resyncs,snapshots,loss_pct\n";
    }
    std::ofstream trace;
    if (!options.trace_path.empty()) {
        trace.open(options.trace_path, std::ios::binary);
        if (!trace) {
            std::fprintf(stderr, "could not open trace path: %s\n", options.trace_path.c_str());
            return 1;
        }
    }
    uint64_t last_trace_us = 0;

    const auto start = std::chrono::steady_clock::now();
    uint64_t last_stats_us = 0;
    std::printf("RealtimeNetSync client connecting to %s (interp %d ms, prediction %s)\n",
                UdpSocket::format_endpoint(server_endpoint).c_str(), options.interp_ms,
                options.predict ? "on" : "off");
    std::fflush(stdout);

    while (g_running != 0) {
        const uint64_t now = now_us(start);
        if (static_cast<double>(now) >= options.duration * 1'000'000.0) {
            break;
        }
        client.update(now);

        if (trace.is_open() && client.joined() && client.has_world() &&
            now - last_trace_us >= 50'000) {
            last_trace_us = now;
            const Tick target = client.render_tick();
            EntityState local;
            bool have_local = false;
            if (options.predict) {
                have_local = client.predicted_state_at(target, local);
            } else if (const EntityState* latest =
                           client.latest_snapshot().get(client.entity_id())) {
                local = *latest;
                have_local = true;
            }
            write_trace(trace, target, client.entity_id(), client.render_world(),
                        have_local ? &local : nullptr);
        }

        if (now - last_stats_us >= 1'000'000) {
            last_stats_us = now;
            const double seconds = static_cast<double>(now) / 1'000'000.0;
            std::printf("[t=%5.1fs] joined=%d entity=%u tick=%u snapshots=%u rtt=%.1fms "
                        "corrections=%u resyncs=%u\n",
                        seconds, client.joined() ? 1 : 0, static_cast<unsigned>(client.entity_id()),
                        static_cast<unsigned>(client.next_tick()), client.snapshots_received(),
                        client.rtt_ms(), client.corrections(), client.resyncs());
            std::fflush(stdout);
            if (csv) {
                csv << seconds << ',' << (client.joined() ? 1 : 0) << ','
                    << static_cast<unsigned>(client.entity_id()) << ',' << client.rtt_ms() << ','
                    << client.corrections() << ',' << client.resyncs() << ','
                    << client.snapshots_received() << ',' << (client.loss_rate() * 100.0) << "\n";
                csv.flush();
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const bool converged = client.joined() && client.snapshots_received() > 0;
    std::printf("\nclient summary: joined=%d entity=%u snapshots=%u (full=%u delta=%u) "
                "rtt=%.1fms corrections=%u max_correction=%.3f resyncs=%u\n",
                client.joined() ? 1 : 0, static_cast<unsigned>(client.entity_id()),
                client.snapshots_received(), client.full_snapshots_received(),
                client.delta_snapshots_received(), client.rtt_ms(), client.corrections(),
                client.max_correction(), client.resyncs());
    if (!converged) {
        std::fprintf(stderr, "client did not converge: no snapshot received\n");
        return 1;
    }
    std::printf("converged: %u snapshots from authoritative server\n", client.snapshots_received());
    return 0;
}
