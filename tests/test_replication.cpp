#include "tiny_test.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

#include "netsync/client.hpp"
#include "netsync/link.hpp"
#include "netsync/protocol.hpp"
#include "netsync/server.hpp"

using namespace netsync;

namespace {

struct Harness {
    LinkEmulator link;
    Server server;
    std::unique_ptr<ITransport> client_transport;
    std::unique_ptr<Client> client;
    uint64_t now_us = 0;

    Harness(const LinkParams& params, const ServerConfig& server_config,
            const ClientConfig& client_config)
        : link(params), server(server_config, 0) {
        auto server_transport = link.make_transport(true);
        server.accept_transport(link.endpoint_b(), std::move(server_transport), 0);
        client_transport = link.make_transport(false);
        client =
            std::make_unique<Client>(client_transport.get(), link.endpoint_a(), client_config, 0);
    }

    void step() {
        now_us += 1000;
        link.advance(1000);
        server.update(now_us);
        client->update(now_us);
    }

    void run_ms(int ms) {
        for (int i = 0; i < ms; ++i) {
            step();
        }
    }
};

double distance(const Vec3& a, const Vec3& b) {
    const Fixed dx = a.x - b.x;
    const Fixed dy = a.y - b.y;
    const Fixed dz = a.z - b.z;
    return std::sqrt(static_cast<double>((dx * dx + dy * dy + dz * dz).to_float()));
}

double remote_error_sample(const Server& server, const Client& client) {
    const Tick render_tick = client.render_tick();
    const World* truth = server.history_at(render_tick);
    if (truth == nullptr) {
        return -1.0;
    }
    const World rendered = client.render_world();
    double sum = 0.0;
    size_t count = 0;
    for (uint16_t i = 0; i < truth->count(); ++i) {
        const EntityState& expected = truth->entities()[i];
        if (expected.id == client.entity_id()) {
            continue;
        }
        const EntityState* actual = rendered.get(expected.id);
        if (actual == nullptr) {
            continue;
        }
        const double error = distance(expected.pos, actual->pos);
        sum += error * error;
        ++count;
    }
    if (count == 0) {
        return -1.0;
    }
    return std::sqrt(sum / static_cast<double>(count));
}

double average_remote_error(Harness& harness, int samples) {
    double sum = 0.0;
    int count = 0;
    for (int i = 0; i < samples; ++i) {
        const double value = remote_error_sample(harness.server, *harness.client);
        if (value >= 0.0) {
            sum += value;
            ++count;
        }
        harness.step();
    }
    return count == 0 ? -1.0 : sum / static_cast<double>(count);
}

} // namespace

TEST_CASE("client joining mid-session converges to the server state") {
    LinkParams params;
    params.latency_ms = 15.0;
    params.seed = 11;
    ServerConfig server_config;
    server_config.entity_count = 16;
    server_config.enable_bots = true;
    Server server(server_config, 0);
    LinkEmulator link(params);
    auto server_transport = link.make_transport(true);
    server.accept_transport(link.endpoint_b(), std::move(server_transport), 0);

    uint64_t now = 0;
    for (int ms = 0; ms < 3000; ++ms) {
        now += 1000;
        link.advance(1000);
        server.update(now);
    }
    auto client_transport = link.make_transport(false);
    ClientConfig client_config;
    client_config.interp_ms = 100;
    Client client(client_transport.get(), link.endpoint_a(), client_config, now);

    for (int ms = 0; ms < 6000; ++ms) {
        now += 1000;
        link.advance(1000);
        server.update(now);
        client.update(now);
    }

    CHECK(client.joined());
    CHECK(client.snapshots_received() > 0);
    CHECK_NE(client.entity_id(), 0);
    const World* truth = server.history_at(client.latest_snapshot_tick());
    CHECK(truth != nullptr);
    if (truth != nullptr) {
        CHECK_EQ(client.latest_snapshot().hash(), truth->hash());
    }
    std::cout << "    joined entity " << client.entity_id() << " after server tick "
              << server.tick() << ", snapshots " << client.snapshots_received() << "\n";
}

TEST_CASE("zero-latency prediction matches the server world every tick") {
    LinkParams params;
    params.seed = 3;
    ServerConfig server_config;
    server_config.entity_count = 1;
    server_config.enable_bots = false;
    ClientConfig client_config;
    client_config.interp_ms = 0;
    Harness harness(params, server_config, client_config);
    harness.run_ms(3000);

    CHECK(harness.client->joined());
    CHECK(harness.client->corrections() == 0);

    int compared = 0;
    int mismatches = 0;
    const Tick end = harness.server.tick();
    for (Tick tick = 2; tick + 20 < end; ++tick) {
        const World* truth = harness.server.history_at(tick);
        const uint64_t predicted = harness.client->predicted_hash_at(tick);
        if (truth == nullptr || predicted == 0) {
            continue;
        }
        ++compared;
        if (predicted != truth->hash()) {
            ++mismatches;
        }
    }
    std::cout << "    compared " << compared << " predicted ticks, mismatches " << mismatches
              << ", corrections " << harness.client->corrections() << "\n";
    CHECK(compared > 100);
    CHECK_EQ(mismatches, 0);
}

TEST_CASE("prediction error and corrections stay bounded at 100 ms RTT and 2 percent loss") {
    LinkParams params;
    params.latency_ms = 50.0;
    params.jitter_ms = 10.0;
    params.loss_pct = 2.0;
    params.seed = 42;
    ServerConfig server_config;
    server_config.entity_count = 32;
    server_config.enable_bots = true;
    ClientConfig client_config;
    client_config.interp_ms = 100;
    Harness harness(params, server_config, client_config);
    harness.run_ms(5000);

    double sum_sq = 0.0;
    double max_error = 0.0;
    int samples = 0;
    for (int ms = 0; ms < 5000; ++ms) {
        harness.step();
        if (!harness.client->joined()) {
            continue;
        }
        const Tick server_tick = harness.server.tick();
        EntityState predicted;
        if (!harness.client->predicted_state_at(server_tick, predicted)) {
            continue;
        }
        const EntityState* truth = harness.server.world().get(predicted.id);
        if (truth == nullptr) {
            continue;
        }
        const double error = distance(predicted.pos, truth->pos);
        sum_sq += error * error;
        max_error = std::max(max_error, error);
        ++samples;
    }
    const double rms = samples > 0 ? std::sqrt(sum_sq / samples) : 0.0;
    const double corrections_per_sec = harness.client->corrections() / 10.0;
    std::cout << "    predicted RMS " << rms << " units, max " << max_error << " units, "
              << corrections_per_sec << " corrections/s, RTT " << harness.client->rtt_ms()
              << " ms\n";
    CHECK(rms < 0.25);
    CHECK(max_error < 0.75);
    CHECK(corrections_per_sec < 5.0);
}

TEST_CASE("100 percent loss for 2 seconds triggers resync and full recovery") {
    LinkParams params;
    params.latency_ms = 30.0;
    params.jitter_ms = 5.0;
    params.seed = 77;
    ServerConfig server_config;
    server_config.entity_count = 16;
    ClientConfig client_config;
    client_config.interp_ms = 100;
    Harness harness(params, server_config, client_config);
    harness.run_ms(2000);
    const uint32_t resyncs_before = harness.client->resyncs();

    LinkParams outage = params;
    outage.loss_pct = 100.0;
    harness.link.set_params(outage);
    harness.run_ms(2000);
    harness.link.set_params(params);
    harness.run_ms(3000);

    CHECK(harness.client->joined());
    CHECK(harness.client->resyncs() > resyncs_before);
    const World* truth = harness.server.history_at(harness.client->latest_snapshot_tick());
    CHECK(truth != nullptr);
    if (truth != nullptr) {
        CHECK_EQ(harness.client->latest_snapshot().hash(), truth->hash());
    }
    std::cout << "    resyncs " << harness.client->resyncs() << ", snapshots "
              << harness.client->snapshots_received() << "\n";
}

TEST_CASE("interpolation lowers measured remote position error") {
    LinkParams params;
    params.latency_ms = 80.0;
    params.jitter_ms = 10.0;
    params.loss_pct = 1.0;
    params.seed = 2024;
    ServerConfig server_config;
    server_config.entity_count = 32;
    server_config.enable_bots = true;
    ClientConfig interpolated;
    interpolated.interp_ms = 100;
    ClientConfig nearest;
    nearest.interp_ms = 0;

    Harness on(params, server_config, interpolated);
    Harness off(params, server_config, nearest);
    on.run_ms(2000);
    off.run_ms(2000);
    const double error_on = average_remote_error(on, 4000);
    const double error_off = average_remote_error(off, 4000);
    std::cout << "    remote RMS interpolated " << error_on << " vs nearest " << error_off
              << " units\n";
    CHECK(error_on >= 0.0);
    CHECK(error_off >= 0.0);
    CHECK(error_on < error_off);
}

TINY_TEST_MAIN()
