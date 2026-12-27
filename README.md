# RealtimeNetSync

A multiplayer networking library in C++20, with a server, a client and a benchmark.
The server owns the game state at 60 ticks a second and sends compact UDP snapshots.
Clients predict their own movement and smooth everyone else's.

Tested on GitHub's Ubuntu and macOS runners. The real-UDP numbers come from the Ubuntu
one (4 virtual CPUs, AMD EPYC); the tick times in `results/raw.csv` come from an
Apple Silicon Mac.

## Results

### Real UDP against the emulator

I built the project against a link emulator, so I wanted to know if its numbers hold on
real sockets. `scripts/real_udp.py` runs the real server and one process per client.
Each client has its own network namespace and address, with Linux `tc netem` adding the
same delay, jitter and loss that the emulator uses.

128 entities, 20-second runs, first 5 seconds left out. Errors are in world units
(the arena is 256 wide).
Source: [`results/real_udp.csv`](results/real_udp.csv).

| Link, 64 clients | Run on | KB/s per client | Lost snapshots | Corrections per client per second | Other players' error (RMS) | Own error (RMS) |
|---|---|---|---|---|---|---|
| LAN: 5 ms | Emulator | 88.9 | 0% | 0 | 0 | 0 |
| | Real UDP | 88.9 | 0% | 0 | 0 | 0 |
| Broadband: 60 ± 10 ms, 0.5% loss | Emulator | 91.3 | 0.53% | 0 | 0 | 0.009 |
| | Real UDP | 91.5 | 0.78% | 0 | 0.0004 | 0.008 |
| Mobile: 180 ± 30 ms, 5% loss | Emulator | 96.1 | 5.1% | 0.014 | 0.141 | 0.009 |
| | Real UDP | 96.3 | 9.1% | 0.037 | 0.157 | 0.009 |

Delays are one way. No client failed or needed a resync in any run.

- **Bandwidth agrees within 1%.**
- **Real UDP loses almost twice as many snapshots.** An average snapshot is about 1,600
  bytes, which does not fit in a normal 1,500-byte packet, so it is split in two and
  losing either half loses it. The emulator treats a snapshot as one packet. With
  9,000-byte packets, real loss drops to 4.9% and the error to 0.141, like the emulator.
- **The mobile error is mostly from the interpolation delay, not from loss.** Clients
  draw other players 100 ms in the past, but mobile snapshots are 180 ms old, so
  clients are always guessing ahead. With a 300 ms delay the error at 16 clients falls
  from 0.156 to 0.002.
- **Real sockets cost server time.** The slowest 1% of ticks at 64 clients took up to
  1.4 ms, against 0.23 ms in the emulator. A tick has 16.7 ms to spend.

### Emulator only

Source: [`results/summary.md`](results/summary.md) (8-second runs, joining included).

| 128 clients | KB/s per client | Smaller than full snapshots | Tick p99 |
|---|---|---|---|
| LAN | 80.3 | 1.51x | 0.23 ms |
| Broadband | 84.0 | 1.44x | 0.41 ms |
| Mobile | 92.7 | 1.29x | 0.45 ms |

| 64 clients | Other players' error, interpolation on / off | Own error, prediction on / off |
|---|---|---|
| Broadband | 0.000 / 0.677 | 0.009 / 0.349 |
| Mobile | 0.140 / 1.912 | 0.007 / 1.145 |

These runs show about one correction per client per second. Most of that is the first
few seconds after joining, before the client knows its delay.

## How it works

- **Snapshots.** The server sends only what changed since the last snapshot the client
  confirmed. If one is lost, the next still carries the change, so nothing is resent.
- **Packets.** A 10-byte header carries a sequence number and confirms the last 33
  packets. Fields are packed by bit. Events that must arrive use a separate reliable channel.
- **Prediction.** Clients apply their own input at once, then replay it from the
  server's state if the two differ.
- **Same result everywhere.** The simulation uses fixed-point integers only, and every
  snapshot carries a hash of the world, so a client notices if it drifts and asks for
  a full snapshot.

Code: simulation in `src/sim`, wire format in `src/proto`, transport and emulator in
`src/net`, server and client in `src/game`.

## What was tested

Tested:
- 22 unit and integration tests, also run with address and undefined-behaviour sanitizers.
- One minute with 128 clients and 256 entities on the emulated mobile link.
- Real sockets with up to 64 client processes, with added delay, jitter and loss.

Not tested:
- The internet, a mobile network, or two separate computers.
- More than 64 clients on real sockets, or more than 128 in the emulator.
- Packet reordering on real UDP beyond what jitter causes.

## How to run

```sh
cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
ctest --test-dir build --output-on-failure

# server and client
./build/apps/netsync_server --port 40000 --duration 12 &
./build/apps/netsync_client --host 127.0.0.1 --port 40000 --duration 10

# emulator benchmark
bash scripts/run_bench.sh && python3 scripts/analyze.py

# real UDP comparison (Linux, needs root)
sudo python3 scripts/real_udp.py
```

Add `-DNETSYNC_SANITIZE=ON` for the sanitizer build. Every program has `--help`.

## Limitations

- No encryption, login or protection against abusive clients.
- Snapshots over 1,500 bytes depend on the network splitting them, which raises loss.
- Every client gets every entity, however far away.
- When everything moves, sending changes saves only 1.2x to 1.5x.
- The interpolation delay is fixed, so a slow link needs it set by hand.
- One thread does everything, at a fixed 60 ticks a second.

## What I learned

- TODO
- TODO
- TODO
