#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT"

BIN="${NETSYNC_BENCH:-build/apps/netsync_bench}"
if [[ ! -x "$BIN" ]]; then
    echo "benchmark binary not found: $BIN" >&2
    echo "build it first: cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo && cmake --build build -j" >&2
    exit 1
fi

mkdir -p results
OUT="results/raw.csv"
: > "$OUT"

SEED=20240601
DURATION=8
ENTITIES=128

run() {
    echo ">>> netsync_bench $*"
    "$BIN" --seconds "$DURATION" --seed "$SEED" --entities "$ENTITIES" --csv "$OUT" "$@" > /dev/null
}

for scenario in lan broadband mobile; do
    case "$scenario" in
        lan)       LATENCY=5;   JITTER=0;  LOSS=0;   REORDER=0 ;;
        broadband) LATENCY=60;  JITTER=10; LOSS=0.5; REORDER=0 ;;
        mobile)    LATENCY=180; JITTER=30; LOSS=5;   REORDER=2 ;;
    esac
    for clients in 1 16 64 128; do
        run --scenario "$scenario" --clients "$clients" \
            --latency-ms "$LATENCY" --jitter-ms "$JITTER" \
            --loss-pct "$LOSS" --reorder-pct "$REORDER"
    done
done

# Ablations at the broadband scenario, 64 clients.
run --scenario broadband --clients 64 --latency-ms 60 --jitter-ms 10 --loss-pct 0.5 \
    --reorder-pct 0 --delta off
run --scenario broadband --clients 64 --latency-ms 60 --jitter-ms 10 --loss-pct 0.5 \
    --reorder-pct 0 --predict off
run --scenario broadband --clients 64 --latency-ms 60 --jitter-ms 10 --loss-pct 0.5 \
    --reorder-pct 0 --interp-ms 0

# Additional mobile ablations so the README can show interpolation and prediction
# error at the worst modeled link, not only at broadband.
run --scenario mobile --clients 64 --latency-ms 180 --jitter-ms 30 --loss-pct 5 \
    --reorder-pct 2 --predict off
run --scenario mobile --clients 64 --latency-ms 180 --jitter-ms 30 --loss-pct 5 \
    --reorder-pct 2 --interp-ms 0

echo "wrote $OUT ($(wc -l < "$OUT" | tr -d ' ') lines including header)"
