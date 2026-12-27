#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "netsync/client.hpp"
#include "netsync/link.hpp"
#include "netsync/protocol.hpp"
#include "netsync/server.hpp"
#include "netsync/socket.hpp"

using namespace netsync;

namespace {

const char* kCsvHeader =
    "scenario,clients,entities,latency_ms,jitter_ms,loss_pct,reorder_pct,delta,predict,"
    "interp_ms,downstream_bytes_per_client_per_sec,upstream_bytes_per_client_per_sec,"
    "bits_per_entity_per_tick,full_snapshots,delta_snapshots,compression_ratio_vs_full,"
    "full_snapshot_bytes,pos_rms_error_units,pos_p99_error_units,corrections_per_sec,"
    "max_correction_units,resyncs,server_tick_p50_us,server_tick_p99_us,sim_ticks_per_sec,"
    "determinism_hash,remote_rms_error_units,remote_p99_error_units,local_rms_error_units,"
    "local_p99_error_units,measured_loss_pct,bytes_per_snapshot";

struct Options {
    int clients = 16;
    int entities = 128;
    int seconds = 8;
    int skip_seconds = 0;
    double latency_ms = 60.0;
    double jitter_ms = 0.0;
    double loss_pct = 0.0;
    double reorder_pct = 0.0;
    int interp_ms = 100;
    bool delta = true;
    bool predict = true;
    std::string scenario = "custom";
    std::string csv_path;
    uint64_t seed = 20240601;
    bool help = false;
};

void print_usage() {
    std::printf("Usage: netsync_bench [options]\n"
                "  --clients <n>          number of simulated clients (default 16, max 256)\n"
                "  --entities <n>         entities in the world (default 128, max 256)\n"
                "  --seconds <n>          simulated seconds per run (default 8)\n"
                "  --skip-seconds <n>     leave the first n seconds out of every figure (default 0)\n"
                "  --latency-ms <ms>      one-way link latency (default 60)\n"
                "  --jitter-ms <ms>       +/- link jitter (default 0)\n"
                "  --loss-pct <pct>       packet loss percentage (default 0)\n"
                "  --reorder-pct <pct>    packet reordering percentage (default 0)\n"
                "  --interp-ms <ms>       interpolation delay, 0 disables it (default 100)\n"
                "  --delta <on|off>       delta-compressed snapshots (default on)\n"
                "  --predict <on|off>     client-side prediction (default on)\n"
                "  --scenario <name>      label written to the CSV (default custom)\n"
                "  --csv <path>           append one CSV row to this file\n"
                "  --seed <n>             link and bot seed (default 20240601)\n"
                "  --help                 show this help\n");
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

bool parse_uint64(const char* text, uint64_t& value) {
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0') {
        return false;
    }
    value = static_cast<uint64_t>(parsed);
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

bool parse_on_off(const char* text, bool& value) {
    const std::string option = text;
    if (option == "on") {
        value = true;
        return true;
    }
    if (option == "off") {
        value = false;
        return true;
    }
    return false;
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
        } else if (arg == "--clients") {
            if (!next(value) || !parse_int(value, options.clients)) {
                return false;
            }
        } else if (arg == "--entities") {
            if (!next(value) || !parse_int(value, options.entities)) {
                return false;
            }
        } else if (arg == "--seconds") {
            if (!next(value) || !parse_int(value, options.seconds)) {
                return false;
            }
        } else if (arg == "--skip-seconds") {
            if (!next(value) || !parse_int(value, options.skip_seconds)) {
                return false;
            }
        } else if (arg == "--latency-ms") {
            if (!next(value) || !parse_double(value, options.latency_ms)) {
                return false;
            }
        } else if (arg == "--jitter-ms") {
            if (!next(value) || !parse_double(value, options.jitter_ms)) {
                return false;
            }
        } else if (arg == "--loss-pct") {
            if (!next(value) || !parse_double(value, options.loss_pct)) {
                return false;
            }
        } else if (arg == "--reorder-pct") {
            if (!next(value) || !parse_double(value, options.reorder_pct)) {
                return false;
            }
        } else if (arg == "--interp-ms") {
            if (!next(value) || !parse_int(value, options.interp_ms)) {
                return false;
            }
        } else if (arg == "--delta") {
            if (!next(value) || !parse_on_off(value, options.delta)) {
                return false;
            }
        } else if (arg == "--predict") {
            if (!next(value) || !parse_on_off(value, options.predict)) {
                return false;
            }
        } else if (arg == "--scenario") {
            if (!next(value)) {
                return false;
            }
            options.scenario = value;
        } else if (arg == "--csv") {
            if (!next(value)) {
                return false;
            }
            options.csv_path = value;
        } else if (arg == "--seed") {
            if (!next(value) || !parse_uint64(value, options.seed)) {
                return false;
            }
        } else {
            std::fprintf(stderr, "unknown option: %s\n", arg.c_str());
            return false;
        }
    }
    if (options.help) {
        return true;
    }
    if (options.clients < 1 || options.clients > 256 || options.entities < 1 ||
        options.entities > 256 || options.seconds < 1 || options.seconds > 120 ||
        options.skip_seconds < 0 || options.skip_seconds >= options.seconds ||
        options.latency_ms < 0.0 || options.jitter_ms < 0.0 || options.loss_pct < 0.0 ||
        options.loss_pct > 100.0 || options.reorder_pct < 0.0 || options.reorder_pct > 100.0 ||
        options.interp_ms < 0 || options.interp_ms > 1000) {
        std::fprintf(stderr, "option values out of range\n");
        return false;
    }
    return true;
}

uint64_t percentile(std::vector<uint64_t> values, double fraction) {
    if (values.empty()) {
        return 0;
    }
    std::sort(values.begin(), values.end());
    const size_t index = static_cast<size_t>(
        std::min<double>(static_cast<double>(values.size()) - 1.0,
                         std::ceil(fraction * static_cast<double>(values.size())) - 1.0));
    return values[index];
}

double percentile(std::vector<double> values, double fraction) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const size_t index = static_cast<size_t>(
        std::min<double>(static_cast<double>(values.size()) - 1.0,
                         std::ceil(fraction * static_cast<double>(values.size())) - 1.0));
    return values[index];
}

double rms(double sum_sq, uint64_t count) {
    return count == 0 ? 0.0 : std::sqrt(sum_sq / static_cast<double>(count));
}

double distance(const Vec3& a, const Vec3& b) {
    const Fixed dx = a.x - b.x;
    const Fixed dy = a.y - b.y;
    const Fixed dz = a.z - b.z;
    return std::sqrt(static_cast<double>((dx * dx + dy * dy + dz * dz).to_float()));
}

struct Errors {
    double sum_sq = 0.0;
    uint64_t count = 0;
    std::vector<double> samples;
};

void add_error(Errors& errors, double value) {
    errors.sum_sq += value * value;
    ++errors.count;
    errors.samples.push_back(value);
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
    options.entities = std::max(options.entities, options.clients);

    ServerConfig server_config;
    server_config.max_clients = static_cast<uint16_t>(options.clients);
    server_config.entity_count = static_cast<uint16_t>(options.entities);
    server_config.enable_bots = true;
    server_config.delta_enabled = options.delta;
    server_config.bot_seed = static_cast<uint32_t>(options.seed);
    server_config.bandwidth_bytes_per_sec = 0;
    Server server(server_config, 0);

    ClientConfig client_config;
    client_config.interp_ms = static_cast<uint16_t>(options.interp_ms);
    client_config.prediction = options.predict;

    LinkParams link_params;
    link_params.latency_ms = options.latency_ms;
    link_params.jitter_ms = options.jitter_ms;
    link_params.loss_pct = options.loss_pct;
    link_params.reorder_pct = options.reorder_pct;
    link_params.seed = options.seed;
    link_params.mtu = 8192;

    std::vector<std::unique_ptr<LinkEmulator>> links;
    std::vector<std::unique_ptr<ITransport>> client_transports;
    std::vector<std::unique_ptr<Client>> clients;
    links.reserve(static_cast<size_t>(options.clients));
    client_transports.reserve(static_cast<size_t>(options.clients));
    clients.reserve(static_cast<size_t>(options.clients));

    for (int i = 0; i < options.clients; ++i) {
        LinkParams params = link_params;
        params.seed = options.seed + static_cast<uint64_t>(i) * 1000003ull;
        links.push_back(std::make_unique<LinkEmulator>(params));
        LinkEmulator& link = *links.back();
        auto server_transport = link.make_transport(true);
        server.accept_transport(link.endpoint_b(), std::move(server_transport), 0);
        client_transports.push_back(link.make_transport(false));
        clients.push_back(std::make_unique<Client>(client_transports.back().get(),
                                                   link.endpoint_a(), client_config, 0));
    }

    Errors remote_errors;
    Errors local_errors;
    remote_errors.samples.reserve(static_cast<size_t>(options.clients) * 127u * 200u);
    local_errors.samples.reserve(static_cast<size_t>(options.clients) * 200u);
    const uint64_t total_us = static_cast<uint64_t>(options.seconds) * 1'000'000ull;
    const uint64_t warmup_us = 2'000'000ull;
    const uint64_t skip_us = static_cast<uint64_t>(options.skip_seconds) * 1'000'000ull;
    double skipped_corrections = 0.0;
    uint64_t skipped_resyncs = 0;
    uint64_t skipped_upstream = 0;
    uint64_t skipped_downstream = 0;
    uint64_t skipped_snapshots = 0;
    uint64_t skipped_full = 0;
    for (uint64_t now_us = 1000; now_us <= total_us; now_us += 1000) {
        for (auto& link : links) {
            link->advance(1000);
        }
        server.update(now_us);
        for (auto& client : clients) {
            client->update(now_us);
        }

        if (now_us == skip_us) {
            for (auto& client : clients) {
                skipped_corrections += client->corrections();
                skipped_resyncs += client->resyncs();
                skipped_upstream += client->bytes_sent();
            }
            skipped_downstream = server.total_bytes_sent();
            skipped_snapshots = server.total_snapshots();
            skipped_full = server.total_full_snapshots();
        }

        if (now_us > std::max(warmup_us, skip_us) && (now_us / 1000) % 3 == 0) {
            for (auto& client : clients) {
                if (!client->joined() || !client->has_world()) {
                    continue;
                }
                const Tick target = client->render_tick();
                const World* truth = server.history_at(target);
                if (truth == nullptr) {
                    continue;
                }
                const World rendered = client->render_world();
                const EntityId local_id = client->entity_id();
                for (uint16_t i = 0; i < truth->count(); ++i) {
                    const EntityState& expected = truth->entities()[i];
                    if (expected.id == local_id) {
                        continue;
                    }
                    const EntityState* actual = rendered.get(expected.id);
                    if (actual != nullptr) {
                        add_error(remote_errors, distance(expected.pos, actual->pos));
                    }
                }

                EntityState local;
                bool have_local = false;
                if (options.predict) {
                    have_local = client->predicted_state_at(target, local);
                } else {
                    const EntityState* latest = client->latest_snapshot().get(local_id);
                    if (latest != nullptr) {
                        local = *latest;
                        have_local = true;
                    }
                }
                const EntityState* expected_local = truth->get(local_id);
                if (have_local && expected_local != nullptr) {
                    add_error(local_errors, distance(expected_local->pos, local.pos));
                }
            }
        }
    }

    double corrections = 0.0;
    double max_correction = 0.0;
    uint64_t resyncs = 0;
    uint64_t upstream_bytes = 0;
    for (auto& client : clients) {
        corrections += client->corrections();
        max_correction = std::max(max_correction, client->max_correction());
        resyncs += client->resyncs();
        upstream_bytes += client->bytes_sent();
    }

    corrections -= skipped_corrections;
    resyncs -= skipped_resyncs;
    upstream_bytes -= skipped_upstream;

    const uint64_t downstream_bytes = server.total_bytes_sent() - skipped_downstream;
    const uint64_t snapshots = server.total_snapshots() - skipped_snapshots;
    const uint64_t full_snapshots = server.total_full_snapshots() - skipped_full;
    const uint64_t delta_snapshots = snapshots >= full_snapshots ? snapshots - full_snapshots : 0;
    const double runtime = static_cast<double>(options.seconds - options.skip_seconds);
    const double downstream_per_client =
        static_cast<double>(downstream_bytes) / options.clients / runtime;
    const double upstream_per_client =
        static_cast<double>(upstream_bytes) / options.clients / runtime;
    const double bits_per_entity_tick =
        downstream_per_client * 8.0 / (static_cast<double>(options.entities) * 60.0);

    const std::vector<uint8_t> full_snapshot =
        serialize_snapshot_full(server.world(), server.tick());
    const size_t full_snapshot_bytes = full_snapshot.size() + 8 + 10;
    const double bytes_per_snapshot =
        snapshots == 0 ? 0.0
                       : static_cast<double>(downstream_bytes) / static_cast<double>(snapshots);
    const double compression_ratio =
        bytes_per_snapshot > 0.0 ? static_cast<double>(full_snapshot_bytes) / bytes_per_snapshot
                                 : 0.0;

    const Errors all_errors = [&]() {
        Errors combined;
        combined.sum_sq = remote_errors.sum_sq + local_errors.sum_sq;
        combined.count = remote_errors.count + local_errors.count;
        combined.samples = remote_errors.samples;
        combined.samples.insert(combined.samples.end(), local_errors.samples.begin(),
                                local_errors.samples.end());
        return combined;
    }();

    const std::vector<uint64_t> tick_durations_all = server.tick_durations_us();
    std::vector<uint64_t> tick_durations = tick_durations_all;
    const size_t warmup_ticks = 120;
    if (tick_durations.size() > warmup_ticks) {
        tick_durations.erase(tick_durations.begin(), tick_durations.begin() + warmup_ticks);
    }
    const uint64_t p50 = percentile(tick_durations, 0.50);
    const uint64_t p99 = percentile(tick_durations, 0.99);
    const double sim_ticks_per_sec =
        runtime > 0.0 ? static_cast<double>(server.tick()) / options.seconds : 0.0;
    double loss_sum = 0.0;
    size_t loss_sessions = 0;
    for (const auto& stats : server.client_stats()) {
        if (stats.active) {
            loss_sum += stats.loss_rate;
            ++loss_sessions;
        }
    }
    const double measured_loss =
        loss_sessions == 0 ? 0.0 : (loss_sum / static_cast<double>(loss_sessions)) * 100.0;

    std::ostringstream row;
    row << options.scenario << ',' << options.clients << ',' << options.entities << ','
        << std::fixed << std::setprecision(2) << options.latency_ms << ',' << options.jitter_ms
        << ',' << options.loss_pct << ',' << options.reorder_pct << ','
        << (options.delta ? "on" : "off") << ',' << (options.predict ? "on" : "off") << ','
        << options.interp_ms << ',' << std::setprecision(3) << downstream_per_client << ','
        << upstream_per_client << ',' << bits_per_entity_tick << ',' << full_snapshots << ','
        << delta_snapshots << ',' << compression_ratio << ',' << full_snapshot_bytes << ','
        << rms(all_errors.sum_sq, all_errors.count) << ',' << percentile(all_errors.samples, 0.99)
        << ',' << (corrections / runtime) << ',' << max_correction << ',' << resyncs << ',' << p50
        << ',' << p99 << ',' << sim_ticks_per_sec << ',' << "0x" << std::hex << server.hash()
        << std::dec << ',' << rms(remote_errors.sum_sq, remote_errors.count) << ','
        << percentile(remote_errors.samples, 0.99) << ','
        << rms(local_errors.sum_sq, local_errors.count) << ','
        << percentile(local_errors.samples, 0.99) << ',' << measured_loss << ','
        << bytes_per_snapshot;

    const std::string line = row.str();
    std::printf("%s\n", line.c_str());

    if (!options.csv_path.empty()) {
        bool write_header = false;
        {
            std::ifstream existing(options.csv_path);
            write_header = !existing.good() || existing.peek() == std::ifstream::traits_type::eof();
        }
        std::ofstream csv(options.csv_path, std::ios::app);
        if (!csv) {
            std::fprintf(stderr, "could not open CSV path: %s\n", options.csv_path.c_str());
            return 1;
        }
        if (write_header) {
            csv << kCsvHeader << "\n";
        }
        csv << line << "\n";
    }
    return 0;
}
