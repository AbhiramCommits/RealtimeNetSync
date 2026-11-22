# RealtimeNetSync

An authoritative-server real-time multiplayer networking system in C++20: a reusable
library plus headless server, client, and benchmark binaries. It implements a custom
bit-packed UDP protocol with delta-compressed snapshots, client-side prediction and
server reconciliation, entity interpolation/extrapolation, a deterministic fixed-point
simulation, and a seeded link emulator with a benchmark harness that measures bandwidth,
compression, position error, and tick latency under realistic network conditions.

## Architecture

```
bot input ──► Client::update ──► predicted World at tick T + lead
                   │                     │
                   │ InputFrame          │ snap to server state and replay
                   │ (last 8 inputs)     │ buffered inputs on correction
                   ▼                     │
            LinkEmulator / UDP ◄─────────┘
                   │  latency, jitter, loss, reorder, duplicate, MTU
                   ▼
            Server::update ──► World::step (fixed 60 Hz, canonicalized)
                   │
                   ├─ per-client input jitter buffer, starvation extrapolation
                   ├─ per-client delta baseline: last ACKED transmitted snapshot
                   └─ SnapshotFull / SnapshotDelta + 64-bit world hash
                                      │
                                      ▼
                         Client SnapshotBuffer (tick history)
                                      │
                         render at server estimate − interpolation delay
                                      │
                         interpolate bracketing snapshots, or extrapolate
                         from velocity for a capped number of ticks, then freeze
```

### Modules

| Area | Files | Responsibility |
|---|---|---|
| Deterministic core | `include/netsync/fixed.hpp`, `types.hpp`, `sim.hpp`, `src/sim/sim.cpp` | 16.16 fixed-point scalar and `Vec3`; 256-entity `World`; input acceleration, speed clamp, integration, arena bounce, friction; FNV-1a world hash. |
| Wire format | `include/netsync/bitstream.hpp`, `protocol.hpp`, `src/proto/*` | Bounds-checked MSB-first bit streams, varints, quantized fields, packet header, all message codecs, full and delta snapshot codecs. |
| Transport | `include/netsync/socket.hpp`, `connection.hpp`, `link.hpp`, `src/net/socket.cpp`, `connection.cpp`, `link.cpp` | Non-blocking BSD UDP socket; abstract `ITransport`; acks, RTT/jitter EWMA, loss window, reliable-ordered events, token-bucket pacing, timeout; deterministic seeded link emulator. |
| Replication | `include/netsync/snapshot_buffer.hpp`, `server.hpp`, `client.hpp`, `src/game/*` | Authoritative 60 Hz loop, per-client baselines, prediction, reconciliation, interpolation/extrapolation, desync detection and resync. |
| Apps | `apps/server_main.cpp`, `client_main.cpp`, `bench_main.cpp` | Real UDP server and scripted bot client; in-process benchmark harness over the virtual clock. |
| Tests and tooling | `tests/*`, `scripts/*`, `results/*` | Hand-rolled test framework, 22 test cases, benchmark runner, stdlib-only analysis and tables. |

### Packet header

The packet header is 75 bits, zero-padded to 10 bytes. Payload bytes follow.

| Field | Width | Notes |
|---|---|---|
| magic | 8 | `0x4E` (`'N'`) |
| packet type | 3 | 0 Hello, 1 Welcome, 2 InputFrame, 3 SnapshotFull, 4 SnapshotDelta, 5 AckSnapshot, 6 Control, 7 Event |
| sequence | 16 | starts at 1; 0 is the "nothing received" ack sentinel |
| ack | 16 | most recent sequence received from the peer |
| ack bitfield | 32 | bit *i* means sequence `ack − 1 − i` was received |

Every packet carries the peer's ack state, so acks ride on snapshots and input frames
without a separate ack message. Snapshot payloads append a 64-bit FNV-1a hash of the
world the client will hold after applying the snapshot.

Control messages carry a 2-bit subtype: `ResyncRequest` (with last-good tick and reason)
or `Disconnect`. Event messages use a reliable-ordered channel with a 32-bit internal
event id and a bounded pending queue.

### Snapshot encoding

| Message | Payload |
|---|---|
| SnapshotFull | tick (32), entity count (9), then each entity |
| SnapshotDelta | baseline tick (32), tick (32), changed count (varint), then per changed entity: index delta (varint), 6-bit field mask, changed fields |

| Entity field | Width | Range / resolution |
|---|---|---|
| id | 16 | 1..256 |
| position x/y/z | 16 each | 0..256 units, 1/256 unit |
| velocity x/y/z | 12 each | −16..16 units/s, 0.0078 units/s |
| yaw | 9 | 512 steps over the 16-bit angle range |
| anim | 8 | button/animation bits |
| health | 8 | 0..255 |

The 6-bit per-entity field mask is: bit 0 position, bit 1 velocity, bit 2 yaw, bit 3
anim, bit 4 health, bit 5 entity id (new entity). An InputFrame stores a 4-bit count and
up to 8 redundant 72-bit `PlayerInput` records. An unchanged-world delta is 9 bytes.

## Design notes

**UDP with application acks, not TCP.** Snapshots are time-critical and
latest-wins: if one is lost, the next delta can carry everything since the last
acknowledged baseline, so waiting for a TCP retransmission would only add head-of-line
blocking. TCP also hides loss from the transport layer, which makes bandwidth and
latency compensation measurements meaningless. Application-level acks provide RTT,
jitter, loss, and delivery bookkeeping while snapshots remain unreliable. Game events
that must not be lost use a separate reliable-ordered channel on the same packets.

**The 32-bit ack bitfield.** `ack` names the newest received sequence; each bit of
`ack_bitfield` says whether one of the 32 sequences before it arrived, for a 33-packet
window. `sequence_greater_than()` does 16-bit serial arithmetic, so comparison is
correct across the 65535 → 0 wrap. A packet is not declared lost merely because one
ack's window has a zero bit: reordering means it may still be in flight. It is declared
lost when the peer's ack window slides past it or after a 2-second expiry. That keeps
the measured loss rate honest under reordering.

**Per-client delta baselines.** The server keeps the world it last transmitted and the
client acknowledged as the client's baseline. A delta is always relative to that
baseline, not to the previous delta. If a delta is lost, the next delta still references
the same older baseline and therefore re-sends every change since then; loss is
self-healing without retransmitting snapshots. A full snapshot is sent at join and until
the first ack, and whenever a baseline is invalid. The client keeps a 64-snapshot tick
history, and a delta whose baseline is absent triggers a resync. Ack messages carry the
client's world hash, so the server can validate that both sides really held the same
baseline. A separate per-snapshot transmitted-world record lets the server know exactly
what the client will hold after applying a partial (fidelity-reduced) delta.

**Fixed-point determinism.** All simulation arithmetic is 32-bit 16.16 integer
math, including a Newton integer square root for speed clamping. No floating point
enters `World::step`. The server canonicalizes position, velocity, and yaw onto the wire
grid after every tick; the client does the same in prediction and replay, so a
zero-latency client reproduces the server hash exactly tick for tick. The FNV-1a hash
covers the defined entity fields only, not padding bytes.

**Resync fallback.** The client requests a resync when a delta's baseline is missing,
when a decoded world hash does not match the transmitted hash for 30 consecutive
snapshots, or when a snapshot arrives more than 90 ticks after the previous one. It also
requests one after a long outage. The server forces a full snapshot on
`ResyncRequest`, invalidates a baseline after one second without acks, and throttles
snapshot sends until the client is heard from again. On a full snapshot the client
rebases its predicted world and replays every buffered input from that tick to its
current tick.

## How to run

```sh
cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Real UDP demo (two terminals, or background the server as shown):

```sh
./build/apps/netsync_server --port 40000 --duration 12 &
./build/apps/netsync_client --host 127.0.0.1 --port 40000 --duration 10
```

Both exit 0; the client reports `converged` and a non-zero snapshot count. Every binary
supports `--help`. The server accepts `--port`, `--tick-rate` (must be 60; the
simulation tick is fixed), `--max-clients`, `--bandwidth-kbps`, `--entities`,
`--duration`. The client accepts `--host`, `--port`, `--interp-ms`, `--predict on|off`,
`--duration`, `--csv`. The benchmark accepts `--clients`, `--entities`, `--seconds`,
`--latency-ms`, `--jitter-ms`, `--loss-pct`, `--reorder-pct`, `--interp-ms`,
`--delta on|off`, `--predict on|off`, `--scenario`, `--csv`, `--seed`.

Sanitizer build:

```sh
cmake -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DNETSYNC_SANITIZE=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```

Benchmarks and analysis:

```sh
bash scripts/run_bench.sh && python3 scripts/analyze.py
```

`scripts/analyze.py --check --csv <file>` validates that every required CSV column is
present and exits non-zero otherwise; CI uses it after a short benchmark run.

## Results

All figures below come from `results/raw.csv` / `results/summary.md` (17 runs, fixed seed
20240601, 8 simulated seconds per cell, 128 entities, in-process `LinkEmulator`) and
from the test binaries' measured output. Server tick times are wall-clock p50/p99 with
the first 2 simulated seconds excluded as warm-up. Tick times are machine-specific; the
bandwidth, compression, and error figures are reproducible with the same seed.

### Bandwidth

| Scenario | Clients | Downstream B/s/client | kbit/s/client | Upstream B/s/client | bits/entity/tick |
|---|---|---|---|---|---|
| lan | 1 | 89,760.1 | 718.1 | 6,395.1 | 93.5 |
| lan | 16 | 88,625.9 | 709.0 | 6,395.1 | 92.3 |
| lan | 64 | 84,947.5 | 679.6 | 6,395.1 | 88.5 |
| lan | 128 | 80,286.4 | 642.3 | 6,395.1 | 83.6 |
| broadband | 1 | 93,064.8 | 744.5 | 6,307.5 | 96.9 |
| broadband | 16 | 91,836.5 | 734.7 | 6,333.7 | 95.7 |
| broadband | 64 | 88,506.4 | 708.1 | 6,334.9 | 92.2 |
| broadband | 128 | 84,049.2 | 672.4 | 6,333.6 | 87.6 |
| mobile | 1 | 96,993.0 | 775.9 | 6,100.8 | 101.0 |
| mobile | 16 | 96,878.0 | 775.0 | 6,157.9 | 100.9 |
| mobile | 64 | 95,082.0 | 760.7 | 6,153.9 | 99.0 |
| mobile | 128 | 92,675.5 | 741.4 | 6,154.7 | 96.5 |

Downstream includes snapshot headers, appended hashes, join fulls, and the partial
deltas sent while the server reduces fidelity under pacing pressure. Upstream is
dominated by the one InputFrame per client tick (up to 8 redundant inputs) plus acks.

### Delta compression

| Scenario | 1 client | 16 clients | 64 clients | 128 clients |
|---|---|---|---|---|
| lan | 1.35x | 1.37x | 1.43x | 1.51x |
| broadband | 1.30x | 1.32x | 1.37x | 1.44x |
| mobile | 1.22x | 1.23x | 1.26x | 1.29x |
| broadband, delta off | — | — | 1.00x | — |

The benchmark's full-snapshot wire size is **2,024 bytes** for its 128 entities. Because
all client-controlled entities and a rotating subset of NPCs move continuously, live
deltas still carry most entities. The protocol microbenchmark isolates the sparse case:
for 64 entities with 10% moving, a full snapshot measured **1,006 bytes**, the delta
**110 bytes**, for **9.14545x** compression; an unchanged 64-entity world produces a
**9-byte** delta. The delta-off ablation at broadband/64 measures 1.00x as expected.

### Latency compensation

Measured at 64 clients; remote error is against the authoritative state at the client's
render tick. `interp OFF` is `--interp-ms 0` (newest snapshot, no delay compensation).
`predict OFF` disables local prediction.

| Scenario | Configuration | Position RMS | Position p99 | Remote RMS | Remote p99 | Local RMS | Local p99 |
|---|---|---|---|---|---|---|---|
| broadband | interp ON / predict ON | 0.0010 | 0.0000 | 0.0000 | 0.0000 | 0.0090 | 0.0470 |
| broadband | interp OFF / predict ON | 0.6740 | 1.0160 | 0.6770 | 1.0160 | 0.0090 | 0.0470 |
| broadband | interp ON / predict OFF | 0.0310 | 0.0000 | 0.0000 | 0.0000 | 0.3490 | 0.5980 |
| mobile | interp ON / predict ON | 0.1400 | 0.5170 | 0.1400 | 0.5190 | 0.0070 | 0.0470 |
| mobile | interp OFF / predict ON | 1.9050 | 2.6410 | 1.9120 | 2.6410 | 0.0090 | 0.0470 |
| mobile | interp ON / predict OFF | 0.1730 | 0.6620 | 0.1400 | 0.5190 | 1.1450 | 1.5940 |

Interpolation lowers remote RMS from 0.6770 to 0.0000 units at broadband and from
1.9120 to 0.1400 units at mobile. Prediction lowers local RMS from 0.3490 to 0.0090 at
broadband and from 1.1450 to 0.0070 at mobile. The residual mobile remote error comes
from 5% loss: a missing target-tick snapshot forces interpolation between neighbors or
capped extrapolation.

### Reliability

| Scenario | Clients | Configured loss | Measured loss | Resyncs | Corrections/s | Max correction (units) |
|---|---|---|---|---|---|---|
| mobile | 1 | 5.00% | 4.30% | 0 | 1.00 | 0.2500 |
| mobile | 16 | 5.00% | 4.86% | 0 | 16.38 | 0.2500 |
| mobile | 64 | 5.00% | 5.05% | 0 | 64.75 | 0.3710 |
| mobile | 128 | 5.00% | 4.86% | 0 | 128.12 | 0.3710 |

Under 5% loss there were **0 resyncs** across all mobile cells. Corrections scale with
client count (about 1.0 per client per second at 64/128 clients); maximum correction
magnitude is 0.3710 units. Measured loss is downstream loss from the server's ack
window; it is slightly below the configured rate because undecided tail packets are not
counted as lost until the window slides or they expire. Lan measured 0.00% and
broadband 0.39–0.49% against 0.50% configured.

### Server throughput

Largest tested configuration:

| Scenario (128 clients) | Tick p50 (µs) | Tick p99 (µs) | Sim ticks/s | 60 Hz headroom |
|---|---|---|---|---|
| lan | 112 | 225 | 59.88 | yes |
| broadband | 207 | 409 | 59.88 | yes |
| mobile | 281 | 454 | 59.88 | yes |

The server sustained **128 clients at 60 Hz with headroom** in every scenario (p99 is
0.225–0.454 ms, far below the 16.67 ms tick); 128 is the largest count in the matrix,
not a measured ceiling. The full p50/p99 table for 1, 16, 64, and 128 clients is in
`results/summary.md`.

### Determinism

The 10,000-tick replay with 64 entities and a scripted LCG input stream produced:

```
0x4a99be358c7e6ea9
```

A fresh `World` replayed with the same inputs produced the identical hash, and the test
asserts equality. Benchmark runs also record their final world hash; for example,
broadband/64 is `0xbf5a9d8e5f001a06` and mobile/128 is `0x79dea9f84bcea2f0`. A same-seed
rerun of broadband/64 reproduced identical bandwidth and error numbers
(88,506.375 B/s/client downstream, 1.37x compression, 0.0010 position RMS).

### Test suite

**22 test cases** across 5 CTest executables (sim 3, protocol 7, connection 6,
replication 5, integration 1). On this macOS/arm64 machine:

| Build | Result | ctest wall time |
|---|---|---|
| RelWithDebInfo | 5/5 executables pass | 40.14 s |
| `-DNETSYNC_SANITIZE=ON` (ASan + UBSan) | 5/5 executables pass | 126.20 s |

The sanitizer run produced no ASan or UBSan reports. The integration soak runs 128
clients, 256 entities, and 60 virtual seconds on the mobile link with a 256 kB/s
per-client cap; it asserts 128/128 clients joined and converged, 0 resyncs (cap 128),
bounded reliable-channel queues (observed max 1 event per peer), and downstream bandwidth
under the cap (190,177 B/s/client).

Reproduce: `bash scripts/run_bench.sh && python3 scripts/analyze.py` (fixed seed
20240601, 8 simulated seconds per cell).

## Limitations and next steps

- **No encryption or authentication.** Packets are plaintext UDP and the server trusts
  the endpoint; there is no handshake authentication, anti-spoofing, or rate limiting
  against abusive peers.
- **Loopback and emulator testing only.** The link emulator models latency, jitter,
  loss, reordering, duplication, and an MTU cap, but results have not been validated on
  a real WAN or mobile network. The real-socket apps poll with a 1 ms sleep, which is
  soft real-time, not RTOS scheduling.
- **No protocol-level fragmentation.** A 256-entity full snapshot is roughly 4 KB. The
  benchmark raises the emulator MTU to 8192 bytes and the loopback demo relies on IP
  fragmentation; on a real 1500-byte path, full snapshots need fragmentation or an
  MTU-aware full-snapshot scheme.
- **No interest management.** Every client receives every entity; there is no spatial
  grid, area-of-interest culling, priority scheduling, or per-entity send interval
  beyond the coarse fidelity-stride fallback under bandwidth pressure.
- **Single-threaded server loop.** Simulation, delta serialization, and socket I/O all
  run on one thread. 128 clients is the largest tested configuration, not a capacity
  ceiling; broader fan-out would need worker threads or batched serialization.
- **Delta compression is modest when everyone moves.** The format masks whole fields
  and uses varint entity-index deltas, but does not delta position values or share a
  per-tick baseline across clients. Live scenarios measured 1.22x–1.51x; sparse motion
  measured 9.15x.
- **Minimal session lifecycle.** There is no matchmaking, NAT traversal, entity
  despawn, reconnect token, or persistent identity. A disconnected client's entity
  becomes bot-controlled; rejoining is a new session.
- **Reliable channel bounds.** The sender caps pending events (1024) and the receiver
  caps out-of-order buffering (4096), but there is no message fragmentation and no
  application-level event delivery guarantee after a full disconnect.
- **Fixed 60 Hz tick.** `--tick-rate` accepts only 60 because the simulation and input
  timing constants are fixed; variable tick rates are not implemented.
