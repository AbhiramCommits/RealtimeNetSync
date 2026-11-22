#!/usr/bin/env python3
"""Analyze RealtimeNetSync benchmark CSV output (Python standard library only)."""

import argparse
import csv
import os
import sys

REQUIRED_COLUMNS = [
    "scenario",
    "clients",
    "entities",
    "latency_ms",
    "jitter_ms",
    "loss_pct",
    "delta",
    "predict",
    "downstream_bytes_per_client_per_sec",
    "upstream_bytes_per_client_per_sec",
    "bits_per_entity_per_tick",
    "full_snapshots",
    "delta_snapshots",
    "compression_ratio_vs_full",
    "pos_rms_error_units",
    "pos_p99_error_units",
    "corrections_per_sec",
    "max_correction_units",
    "resyncs",
    "server_tick_p50_us",
    "server_tick_p99_us",
    "sim_ticks_per_sec",
    "determinism_hash",
]

SCENARIOS = ["lan", "broadband", "mobile"]
CLIENT_COUNTS = [1, 16, 64, 128]
FULL_SNAPSHOT_BYTES_INDEX = "full_snapshot_bytes"
BYTES_PER_SNAPSHOT_INDEX = "bytes_per_snapshot"
INTERP_COLUMN = "interp_ms"
REMOTE_RMS = "remote_rms_error_units"
REMOTE_P99 = "remote_p99_error_units"
LOCAL_RMS = "local_rms_error_units"
LOCAL_P99 = "local_p99_error_units"
MEASURED_LOSS = "measured_loss_pct"


def load_rows(path):
    if not os.path.exists(path):
        raise SystemExit(f"ERROR: CSV not found: {path}")
    with open(path, newline="", encoding="utf-8") as handle:
        reader = csv.DictReader(handle)
        columns = reader.fieldnames or []
        missing = [column for column in REQUIRED_COLUMNS if column not in columns]
        if missing:
            print("ERROR: missing required CSV columns: " + ", ".join(missing), file=sys.stderr)
            sys.exit(1)
        rows = [row for row in reader if any(value for value in row.values())]
    if not rows:
        print("ERROR: CSV has no data rows", file=sys.stderr)
        sys.exit(1)
    for index, row in enumerate(rows, start=2):
        empty = [column for column in REQUIRED_COLUMNS if row.get(column, "") == ""]
        if empty:
            print(
                f"ERROR: line {index} has empty required columns: " + ", ".join(empty),
                file=sys.stderr,
            )
            sys.exit(1)
    return columns, rows


def number(row, column):
    try:
        return float(row[column])
    except (KeyError, TypeError, ValueError):
        return float("nan")


def integer(row, column):
    value = number(row, column)
    return int(round(value)) if value == value else 0


def fmt(value, digits=1):
    if value != value:
        return "n/a"
    return f"{value:,.{digits}f}"


def pct(value):
    return f"{value:.2f}%"


def find_row(rows, scenario, clients, delta="on", predict="on", interp=100):
    for row in rows:
        if (
            row.get("scenario") == scenario
            and integer(row, "clients") == clients
            and row.get("delta") == delta
            and row.get("predict") == predict
            and integer(row, INTERP_COLUMN) == interp
        ):
            return row
    return None


def bar(value, maximum, width=40):
    if maximum <= 0 or value != value:
        return ""
    count = int(round(value / maximum * width))
    return "#" * max(0, min(width, count))


def table(headers, rows):
    lines = ["| " + " | ".join(headers) + " |"]
    lines.append("|" + "|".join("---" for _ in headers) + "|")
    for row in rows:
        lines.append("| " + " | ".join(str(cell) for cell in row) + " |")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--csv", default="results/raw.csv", help="input CSV (default results/raw.csv)")
    parser.add_argument(
        "--out", default="results/summary.md", help="output markdown (default results/summary.md)"
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="validate that every required column is present, then exit",
    )
    args = parser.parse_args()

    columns, rows = load_rows(args.csv)
    if args.check:
        print(
            f"OK: {args.csv} has {len(rows)} data row(s) and all {len(REQUIRED_COLUMNS)} "
            "required columns"
        )
        return 0

    missing_optional = [
        column
        for column in (
            INTERP_COLUMN,
            FULL_SNAPSHOT_BYTES_INDEX,
            BYTES_PER_SNAPSHOT_INDEX,
            REMOTE_RMS,
            REMOTE_P99,
            LOCAL_RMS,
            LOCAL_P99,
            MEASURED_LOSS,
        )
        if column not in columns
    ]
    if missing_optional:
        print(
            "ERROR: missing analysis columns: " + ", ".join(missing_optional), file=sys.stderr
        )
        return 1

    base_rows = {}
    for scenario in SCENARIOS:
        for clients in CLIENT_COUNTS:
            row = find_row(rows, scenario, clients)
            if row is not None:
                base_rows[(scenario, clients)] = row

    seed_line = "fixed seed 20240601"

    bandwidth_rows = []
    for scenario in SCENARIOS:
        for clients in CLIENT_COUNTS:
            row = base_rows.get((scenario, clients))
            if row is None:
                continue
            kbps = number(row, "downstream_bytes_per_client_per_sec") * 8.0 / 1000.0
            bandwidth_rows.append(
                [
                    scenario,
                    clients,
                    fmt(number(row, "downstream_bytes_per_client_per_sec"), 1),
                    fmt(kbps, 1),
                    fmt(number(row, "upstream_bytes_per_client_per_sec"), 1),
                    fmt(number(row, "bits_per_entity_per_tick"), 1),
                ]
            )

    compression_rows = []
    for scenario in SCENARIOS:
        for clients in CLIENT_COUNTS:
            row = base_rows.get((scenario, clients))
            if row is None:
                continue
            compression_rows.append(
                [
                    scenario,
                    clients,
                    f"{integer(row, FULL_SNAPSHOT_BYTES_INDEX):,}",
                    fmt(number(row, BYTES_PER_SNAPSHOT_INDEX), 1),
                    fmt(number(row, "compression_ratio_vs_full"), 2) + "x",
                    f"{integer(row, 'full_snapshots'):,} / {integer(row, 'delta_snapshots'):,}",
                ]
            )
    delta_off = find_row(rows, "broadband", 64, delta="off")
    if delta_off is not None:
        compression_rows.append(
            [
                "broadband (delta off)",
                64,
                f"{integer(delta_off, FULL_SNAPSHOT_BYTES_INDEX):,}",
                fmt(number(delta_off, BYTES_PER_SNAPSHOT_INDEX), 1),
                fmt(number(delta_off, "compression_ratio_vs_full"), 2) + "x",
                f"{integer(delta_off, 'full_snapshots'):,} / "
                f"{integer(delta_off, 'delta_snapshots'):,}",
            ]
        )

    latency_rows = []
    for scenario in ("broadband", "mobile"):
        configurations = [
            ("interp ON / predict ON", find_row(rows, scenario, 64)),
            ("interp OFF / predict ON", find_row(rows, scenario, 64, interp=0)),
            ("interp ON / predict OFF", find_row(rows, scenario, 64, predict="off")),
        ]
        for label, row in configurations:
            if row is None:
                continue
            latency_rows.append(
                [
                    scenario,
                    label,
                    fmt(number(row, "pos_rms_error_units"), 4),
                    fmt(number(row, "pos_p99_error_units"), 4),
                    fmt(number(row, REMOTE_RMS), 4),
                    fmt(number(row, REMOTE_P99), 4),
                    fmt(number(row, LOCAL_RMS), 4),
                    fmt(number(row, LOCAL_P99), 4),
                ]
            )

    reliability_rows = []
    for scenario in SCENARIOS:
        for clients in CLIENT_COUNTS:
            row = base_rows.get((scenario, clients))
            if row is None:
                continue
            reliability_rows.append(
                [
                    scenario,
                    clients,
                    pct(number(row, "loss_pct")),
                    pct(number(row, MEASURED_LOSS)),
                    f"{integer(row, 'resyncs'):,}",
                    fmt(number(row, "corrections_per_sec"), 2),
                    fmt(number(row, "max_correction_units"), 4),
                ]
            )

    throughput_rows = []
    sustained = {}
    for scenario in SCENARIOS:
        maximum = 0
        for clients in CLIENT_COUNTS:
            row = base_rows.get((scenario, clients))
            if row is None:
                continue
            p50 = number(row, "server_tick_p50_us")
            p99 = number(row, "server_tick_p99_us")
            headroom = p99 < 8333.0
            if headroom:
                maximum = max(maximum, clients)
            throughput_rows.append(
                [
                    scenario,
                    clients,
                    fmt(p50, 0),
                    fmt(p99, 0),
                    fmt(number(row, "sim_ticks_per_sec"), 2),
                    "yes" if headroom else "no",
                ]
            )
        sustained[scenario] = maximum

    determinism_rows = []
    for scenario in SCENARIOS:
        for clients in CLIENT_COUNTS:
            row = base_rows.get((scenario, clients))
            if row is not None:
                determinism_rows.append(
                    [scenario, clients, row.get("determinism_hash", "?")]
                )

    lines = []
    lines.append("# RealtimeNetSync benchmark results")
    lines.append("")
    lines.append(
        "Generated by `python3 scripts/analyze.py` from `results/raw.csv` "
        f"({len(rows)} runs). Every run uses the {seed_line}, 8 simulated seconds, "
        "128 entities, and the in-process `LinkEmulator` with a virtual clock. "
        "Bandwidth and error figures are deterministic for that seed; server tick "
        "times are wall-clock measurements with the first 2 simulated seconds "
        "(warm-up) excluded."
    )
    lines.append("")

    lines.append("## Bandwidth")
    lines.append("")
    lines.append(
        table(
            [
                "Scenario",
                "Clients",
                "Downstream B/s/client",
                "kbit/s/client",
                "Upstream B/s/client",
                "bits/entity/tick",
            ],
            bandwidth_rows,
        )
    )
    lines.append("")
    lines.append("Downstream bytes per client per second at 128 clients:")
    lines.append("")
    chart_rows = []
    max_downstream = 0.0
    for scenario in SCENARIOS:
        row = base_rows.get((scenario, 128))
        if row is not None:
            value = number(row, "downstream_bytes_per_client_per_sec")
            max_downstream = max(max_downstream, value)
            chart_rows.append((scenario, value))
    lines.append("```")
    for scenario, value in chart_rows:
        lines.append(f"{scenario:<10} {bar(value, max_downstream):<40} {fmt(value, 0)} B/s")
    lines.append("```")
    lines.append("")

    lines.append("## Delta vs full snapshots")
    lines.append("")
    lines.append(
        table(
            [
                "Scenario",
                "Clients",
                "Full snapshot (bytes)",
                "Avg snapshot (bytes)",
                "Compression",
                "Full / delta snapshots",
            ],
            compression_rows,
        )
    )
    lines.append("")
    lines.append(
        "Compression is the measured full-snapshot wire size divided by the average "
        "snapshot wire size actually sent (payload plus 10-byte packet header; the full "
        "size includes the 8-byte world hash appended to each snapshot)."
    )
    lines.append("")
    chart_rows = []
    max_ratio = 0.0
    for scenario in SCENARIOS:
        row = base_rows.get((scenario, 64))
        if row is not None:
            value = number(row, "compression_ratio_vs_full")
            max_ratio = max(max_ratio, value)
            chart_rows.append((scenario, value))
    if chart_rows:
        lines.append("Compression ratio at 64 clients:")
        lines.append("")
        lines.append("```")
        for scenario, value in chart_rows:
            lines.append(f"{scenario:<10} {bar(value, max_ratio):<40} {fmt(value, 2)}x")
        lines.append("```")
        lines.append("")

    lines.append("## Latency compensation")
    lines.append("")
    lines.append(
        table(
            [
                "Scenario",
                "Configuration (64 clients)",
                "Position RMS",
                "Position p99",
                "Remote RMS",
                "Remote p99",
                "Local RMS",
                "Local p99",
            ],
            latency_rows,
        )
    )
    lines.append("")
    lines.append(
        "Remote error is measured against the authoritative state at the client's "
        "render tick. With interpolation ON the client samples a delayed, buffered "
        "tick; OFF (interp-ms 0) displays the newest snapshot without delay "
        "compensation. Local error compares the client's local entity against the "
        "server at the same render tick, so prediction OFF exposes one-way latency."
    )
    lines.append("")

    lines.append("## Reliability")
    lines.append("")
    lines.append(
        table(
            [
                "Scenario",
                "Clients",
                "Configured loss",
                "Measured loss",
                "Resyncs",
                "Corrections/s",
                "Max correction",
            ],
            reliability_rows,
        )
    )
    lines.append("")

    lines.append("## Server throughput")
    lines.append("")
    lines.append(
        table(
            [
                "Scenario",
                "Clients",
                "Tick p50 (us)",
                "Tick p99 (us)",
                "Sim ticks/s",
                "60 Hz headroom (p99 < 8.33 ms)",
            ],
            throughput_rows,
        )
    )
    lines.append("")
    lines.append(
        "Maximum clients with p99 tick time under half a tick (8.33 ms): "
        + ", ".join(f"{scenario} = {sustained[scenario]}" for scenario in SCENARIOS)
        + "."
    )
    lines.append("")

    lines.append("## Determinism")
    lines.append("")
    lines.append(
        "Each run's final authoritative world hash (same seed and scenario re-runs "
        "produce the same value):"
    )
    lines.append("")
    lines.append(table(["Scenario", "Clients", "World hash"], determinism_rows))
    lines.append("")
    lines.append("Reproduce: `bash scripts/run_bench.sh && python3 scripts/analyze.py`")
    lines.append("")

    output = "\n".join(lines)
    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as handle:
        handle.write(output)

    print(f"wrote {args.out} ({len(rows)} runs)")
    print("")
    print("Headline numbers")
    for scenario in SCENARIOS:
        row = base_rows.get((scenario, 128))
        if row is not None:
            print(
                f"  128-client downstream, {scenario}: "
                f"{fmt(number(row, 'downstream_bytes_per_client_per_sec'), 1)} B/s/client, "
                f"{fmt(number(row, 'bits_per_entity_per_tick'), 1)} bits/entity/tick"
            )
    for scenario in ("broadband", "mobile"):
        row = base_rows.get((scenario, 64))
        if row is not None:
            print(
                f"  {scenario} 64-client compression: "
                f"{fmt(number(row, 'compression_ratio_vs_full'), 2)}x"
            )
    for scenario in ("broadband", "mobile"):
        on_row = find_row(rows, scenario, 64)
        off_row = find_row(rows, scenario, 64, interp=0)
        if on_row is not None and off_row is not None:
            print(
                f"  {scenario} remote RMS, interp ON/OFF: "
                f"{fmt(number(on_row, REMOTE_RMS), 4)} / {fmt(number(off_row, REMOTE_RMS), 4)} units"
            )
    for scenario in ("broadband", "mobile"):
        on_row = find_row(rows, scenario, 64)
        off_row = find_row(rows, scenario, 64, predict="off")
        if on_row is not None and off_row is not None:
            print(
                f"  {scenario} local RMS, predict ON/OFF: "
                f"{fmt(number(on_row, LOCAL_RMS), 4)} / {fmt(number(off_row, LOCAL_RMS), 4)} units"
            )
    mobile = base_rows.get(("mobile", 64))
    if mobile is not None:
        print(
            f"  mobile 64-client: measured loss {pct(number(mobile, MEASURED_LOSS))}, "
            f"resyncs {integer(mobile, 'resyncs')}, "
            f"corrections/s {fmt(number(mobile, 'corrections_per_sec'), 2)}, "
            f"max correction {fmt(number(mobile, 'max_correction_units'), 4)} units"
        )
    for scenario in SCENARIOS:
        row = base_rows.get((scenario, 128))
        if row is not None:
            print(
                f"  server tick at 128 clients, {scenario}: "
                f"p50 {fmt(number(row, 'server_tick_p50_us'), 0)} us, "
                f"p99 {fmt(number(row, 'server_tick_p99_us'), 0)} us"
            )
    print(
        "  max clients at 60 Hz with headroom: "
        + ", ".join(f"{scenario} {sustained[scenario]}" for scenario in SCENARIOS)
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
