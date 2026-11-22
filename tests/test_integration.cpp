#include "tiny_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "netsync/client.hpp"
#include "netsync/link.hpp"
#include "netsync/protocol.hpp"
#include "netsync/server.hpp"

using namespace netsync;

namespace {

constexpr int kClients = 128;
constexpr int kEntities = 256;
constexpr int kSoakSeconds = 60;
constexpr uint64_t kBandwidthBytesPerSec = 256 * 1024;
// No resync storm: one recovery per client is allowed over the full minute.
constexpr uint64_t kResyncCap = 128;
constexpr size_t kPendingEventsCap = 16;

} // namespace

TEST_CASE("integration soak: 128 clients, 256 entities, 60 seconds on mobile") {
    LinkParams mobile;
    mobile.latency_ms = 180.0;
    mobile.jitter_ms = 30.0;
    mobile.loss_pct = 5.0;
    mobile.reorder_pct = 2.0;
    mobile.duplicate_pct = 1.0;
    mobile.mtu = 8192;
    mobile.seed = 20240601;

    ServerConfig server_config;
    server_config.max_clients = kClients;
    server_config.entity_count = kEntities;
    server_config.enable_bots = true;
    server_config.bandwidth_bytes_per_sec = static_cast<uint32_t>(kBandwidthBytesPerSec);
    server_config.bot_seed = 20240601;
    Server server(server_config, 0);

    ClientConfig client_config;
    client_config.interp_ms = 100;
    client_config.prediction = true;

    std::vector<std::unique_ptr<LinkEmulator>> links;
    std::vector<std::unique_ptr<ITransport>> client_transports;
    std::vector<std::unique_ptr<Client>> clients;
    links.reserve(kClients);
    client_transports.reserve(kClients);
    clients.reserve(kClients);

    for (int i = 0; i < kClients; ++i) {
        LinkParams params = mobile;
        params.seed = mobile.seed + static_cast<uint64_t>(i) * 1000003ull;
        links.push_back(std::make_unique<LinkEmulator>(params));
        LinkEmulator& link = *links.back();
        auto server_transport = link.make_transport(true);
        CHECK(server.accept_transport(link.endpoint_b(), std::move(server_transport), 0));
        client_transports.push_back(link.make_transport(false));
        clients.push_back(std::make_unique<Client>(client_transports.back().get(),
                                                   link.endpoint_a(), client_config, 0));
    }

    size_t max_client_pending = 0;
    size_t max_server_pending = 0;
    uint64_t now_us = 0;

    for (int second = 0; second < kSoakSeconds; ++second) {
        server.broadcast_event(0, "tick " + std::to_string(second));
        for (int ms = 0; ms < 1000; ++ms) {
            now_us += 1000;
            for (auto& link : links) {
                link->advance(1000);
            }
            if (ms == 0) {
                for (auto& client : clients) {
                    if (client->joined()) {
                        client->send_chat("client alive");
                    }
                }
            }
            server.update(now_us);
            for (auto& client : clients) {
                client->update(now_us);
            }
            if (ms % 100 == 0) {
                for (auto& client : clients) {
                    max_client_pending = std::max(max_client_pending, client->pending_events());
                }
                max_server_pending = std::max(max_server_pending, server.max_pending_events());
            }
        }
    }

    size_t joined = 0;
    size_t converged = 0;
    uint64_t resyncs = 0;
    for (auto& client : clients) {
        if (client->joined() && client->snapshots_received() > 0) {
            ++joined;
        }
        resyncs += client->resyncs();
        const Tick snapshot_tick = client->latest_snapshot_tick();
        const World* truth = server.history_at(snapshot_tick);
        if (truth != nullptr && client->latest_snapshot().hash() == truth->hash()) {
            ++converged;
        }
    }

    const double per_client_bytes_per_sec =
        static_cast<double>(server.total_bytes_sent()) / kClients / kSoakSeconds;
    std::cout << "    joined=" << joined << "/" << kClients << " converged=" << converged << "/"
              << kClients << " resyncs=" << resyncs << " max_client_pending=" << max_client_pending
              << " max_server_pending=" << max_server_pending
              << " bytes/s/client=" << per_client_bytes_per_sec << "\n";

    CHECK_EQ(joined, static_cast<size_t>(kClients));
    CHECK_EQ(converged, static_cast<size_t>(kClients));
    CHECK(resyncs <= kResyncCap);
    CHECK(max_client_pending <= kPendingEventsCap);
    CHECK(max_server_pending <= kPendingEventsCap);
    CHECK(per_client_bytes_per_sec <= static_cast<double>(kBandwidthBytesPerSec));
    CHECK(server.client_count() == static_cast<size_t>(kClients));
}

TINY_TEST_MAIN()
