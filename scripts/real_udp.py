#!/usr/bin/env python3
"""Compare the link emulator with real UDP between network namespaces.

For each link profile this runs the in-process benchmark, then the real server
and one process per client. Each client has its own namespace and its own veth
pair with ``tc netem`` on both ends. Needs Linux and root. Writes results/real_udp.csv.
"""

import array
import csv
import math
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APPS = ROOT / "build" / "apps"
SEED = 20240601
ENTITIES = 128
SECONDS = 20
WARMUP = 5
ONE = 65536.0
NONE = -(2**31)

# name: one-way latency ms, +/- jitter ms, loss %. The same on both sides.
PROFILES = {"lan": (5, 0, 0), "broadband": (60, 10, 0.5), "mobile": (180, 30, 5)}


def sh(command, check=True):
    return subprocess.run(command.split(), check=check, capture_output=True, text=True)


def set_up_links(profile, mtu, clients):
    """Give every client its own namespace, address and link, like real players."""
    latency, jitter, loss = PROFILES[profile]
    netem = f"root netem limit 20000 delay {latency}ms"
    netem += (f" {jitter}ms" if jitter else "") + (f" loss {loss}%" if loss else "")
    sh("ip netns add ns_server")
    for i in range(clients):
        sh(f"ip netns add ns_c{i}")
        sh(f"ip link add s{i} netns ns_server type veth peer name eth0 netns ns_c{i}")
        for name, dev, host in (("ns_server", f"s{i}", 1), (f"ns_c{i}", "eth0", 2)):
            run = f"ip netns exec {name}"
            sh(f"{run} ip addr add 10.77.{i}.{host}/24 dev {dev}")
            sh(f"{run} ip link set {dev} mtu {mtu} up")
            sh(f"{run} tc qdisc add dev {dev} {netem}")


def tear_down_links(clients):
    for name in ("ns_server", *(f"ns_c{i}" for i in range(clients))):
        sh(f"ip netns del {name}", check=False)


def read_trace(path):
    data = array.array("i")
    data.frombytes(Path(path).read_bytes())
    i = 0
    while i + 3 <= len(data):
        end = i + 3 + 3 * data[i + 2]
        if end > len(data):
            break
        yield data[i], data[i + 1], data[i + 3 : end]
        i = end


def summarize(errors):
    if not errors:
        return "", ""
    errors.sort()
    rms = math.sqrt(sum(e * e for e in errors) / len(errors))
    return round(rms, 4), round(errors[math.ceil(0.99 * len(errors)) - 1], 4)


def position_errors(truth, traces):
    remote, local = [], []
    for path in traces:
        rows = list(read_trace(path))
        for tick, own, seen in rows[WARMUP * 20 :]:
            real = truth.get(tick)
            if real is None:
                continue
            for entity in range(len(real) // 3):
                j = 3 * entity
                if j + 3 > len(seen) or seen[j] == NONE:
                    continue
                error = math.dist(real[j : j + 3], seen[j : j + 3]) / ONE
                (local if entity + 1 == own else remote).append(error)
    return summarize(remote) + summarize(local)


def run_real(profile, clients, interp, mtu):
    set_up_links(profile, mtu, clients)
    with tempfile.TemporaryDirectory() as tmp:
        server = subprocess.Popen(
            f"ip netns exec ns_server {APPS}/netsync_server --max-clients {clients}"
            f" --entities {ENTITIES} --bandwidth-kbps 0 --seed {SEED}"
            f" --duration {SECONDS + 2} --csv {tmp}/server.csv --trace {tmp}/server.bin".split(),
            stdout=subprocess.DEVNULL,
        )
        time.sleep(0.5)
        players = [
            subprocess.Popen(
                f"ip netns exec ns_c{i} {APPS}/netsync_client --host 10.77.{i}.1"
                f" --interp-ms {interp} --duration {SECONDS} --csv {tmp}/c{i}.csv"
                f" --trace {tmp}/c{i}.bin".split(),
                stdout=subprocess.DEVNULL,
            )
            for i in range(clients)
        ]
        failed = sum(player.wait() != 0 for player in players)
        server.wait()
        tear_down_links(clients)

        with open(f"{tmp}/server.csv") as handle:
            rows = [
                {k: float(v) for k, v in row.items()}
                for row in csv.DictReader(handle)
                if WARMUP <= float(row["t_seconds"]) <= SECONDS
            ]
        first, last = rows[0], rows[-1]
        span = last["t_seconds"] - first["t_seconds"]
        snapshots = last["snapshots"] - first["snapshots"]
        corrections, resyncs, rtt = 0.0, 0, []
        for i in range(clients):
            with open(f"{tmp}/c{i}.csv") as handle:
                own = [r for r in csv.DictReader(handle) if float(r["t_seconds"]) >= WARMUP]
            time_span = float(own[-1]["t_seconds"]) - float(own[0]["t_seconds"])
            corrections += (int(own[-1]["corrections"]) - int(own[0]["corrections"])) / time_span
            resyncs += int(own[-1]["resyncs"])
            rtt.append(float(own[-1]["rtt_ms"]))
        truth = {tick: seen for tick, _, seen in read_trace(f"{tmp}/server.bin")}
        errors = position_errors(truth, [f"{tmp}/c{i}.bin" for i in range(clients)])
    return {
        "failed_clients": failed,
        "downstream_bytes_per_client_per_sec": round(
            (last["bytes"] - first["bytes"]) / span / clients
        ),
        "bytes_per_snapshot": round((last["bytes"] - first["bytes"]) / snapshots),
        "full_snapshot_pct": round(100 * (last["full"] - first["full"]) / snapshots, 2),
        "measured_loss_pct": round(last["loss_pct"], 2),
        "corrections_per_client_per_sec": round(corrections / clients, 3),
        "resyncs": resyncs,
        "remote_rms": errors[0],
        "remote_p99": errors[1],
        "local_rms": errors[2],
        "local_p99": errors[3],
        "tick_p99_us": int(last["tick_p99_us"]),
        "rtt_ms": round(sum(rtt) / clients, 1),
    }


def run_emulator(profile, clients, interp):
    latency, jitter, loss = PROFILES[profile]
    with tempfile.TemporaryDirectory() as tmp:
        sh(
            f"{APPS}/netsync_bench --clients {clients} --entities {ENTITIES}"
            f" --seconds {SECONDS} --skip-seconds {WARMUP} --seed {SEED} --latency-ms {latency} --jitter-ms {jitter}"
            f" --loss-pct {loss} --interp-ms {interp} --csv {tmp}/out.csv"
        )
        with open(f"{tmp}/out.csv") as handle:
            row = next(csv.DictReader(handle))
    full, delta = int(row["full_snapshots"]), int(row["delta_snapshots"])
    return {
        "failed_clients": 0,
        "downstream_bytes_per_client_per_sec": round(
            float(row["downstream_bytes_per_client_per_sec"])
        ),
        "bytes_per_snapshot": round(float(row["bytes_per_snapshot"])),
        "full_snapshot_pct": round(100 * full / (full + delta), 2),
        "measured_loss_pct": round(float(row["measured_loss_pct"]), 2),
        "corrections_per_client_per_sec": round(float(row["corrections_per_sec"]) / clients, 3),
        "resyncs": int(row["resyncs"]),
        "remote_rms": float(row["remote_rms_error_units"]),
        "remote_p99": float(row["remote_p99_error_units"]),
        "local_rms": float(row["local_rms_error_units"]),
        "local_p99": float(row["local_p99_error_units"]),
        "tick_p99_us": int(row["server_tick_p99_us"]),
        "rtt_ms": "",
    }


def main():
    if os.geteuid() != 0:
        sys.exit("run as root: network namespaces and tc need it")
    runs = [(p, c, 100) for p in PROFILES for c in (1, 16, 64)] + [("mobile", 16, 300)]
    out = ROOT / "results" / "real_udp.csv"
    writer = None
    with open(out, "w", newline="") as handle:
        for profile, clients, interp in runs:
            for link in ("emulator", "udp_mtu_9000", "udp_mtu_1500"):
                if link == "emulator":
                    result = run_emulator(profile, clients, interp)
                else:
                    result = run_real(profile, clients, interp, int(link[-4:]))
                row = {
                    "profile": profile, "clients": clients, "interp_ms": interp,
                    "link": link, **result,
                }
                if writer is None:
                    writer = csv.DictWriter(handle, row)
                    writer.writeheader()
                writer.writerow(row)
                handle.flush()
                print(row, flush=True)


if __name__ == "__main__":
    main()
