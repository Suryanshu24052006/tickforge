#!/usr/bin/env python3
"""Run spsc_bench and write bench/results/spsc_bench.md.

Usage:
    python bench/run_spsc_bench.py --binary build/bench/spsc_bench --cpus 2,4,6 [--reps 7]

Pick CPUs on three different physical cores (not hyperthread siblings). On hybrid Intel
CPUs use performance cores.
"""

import argparse
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from run_book_bench import cpu_name  # noqa: E402

RESULTS = Path(__file__).resolve().parent / "results"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", required=True)
    ap.add_argument("--cpus", default="-1,-1,-1")
    ap.add_argument("--reps", type=int, default=7)
    ap.add_argument("--items", type=int, default=50_000_000)
    args = ap.parse_args()

    out = subprocess.run(
        [args.binary, "--items", str(args.items), "--reps", str(args.reps), "--cpus", args.cpus],
        check=True, capture_output=True, text=True,
    ).stdout
    data = json.loads(out)
    RESULTS.mkdir(exist_ok=True)
    (RESULTS / "spsc_bench.json").write_text(out)

    q = data["queues"]
    base = next(x for x in q if x["padded"] and x["cached"])["median_msgs_per_s"]
    lines = [
        "# spsc_bench results",
        "",
        "## Queue layouts (1 producer, 1 consumer, uint64 messages, 4096-slot ring)",
        "",
        "| Layout | Median M msgs/s | Min | Max | vs padded + cached |",
        "|---|---:|---:|---:|---:|",
    ]
    for x in q:
        lines.append(
            f"| {x['name']} | {x['median_msgs_per_s'] / 1e6:.1f} | {x['min'] / 1e6:.1f} | "
            f"{x['max'] / 1e6:.1f} | {x['median_msgs_per_s'] / base:.2f}x |"
        )
    p = data["pipeline"]
    lines += [
        "",
        f"## Pipeline vs inline ({p['requests']:,} requests, {p['events']:,} events, FlatBook)",
        "",
        "| Mode | Median M requests/s |",
        "|---|---:|",
        f"| inline (1 thread, no queues) | {p['inline_median_req_per_s'] / 1e6:.2f} |",
        f"| pipeline (3 threads, 2 SPSC queues) | {p['pipeline_median_req_per_s'] / 1e6:.2f} |",
        "",
        f"- Machine: {cpu_name()}",
        f"- Threads pinned to CPUs {data['cpus']} (producer/gateway, consumer/engine, publisher)",
        f"- Method: {data['items']:,} messages per queue run; {data['reps']} runs after 1 warm-up "
        "run; median, min and max reported. Throughput only, no latency percentiles.",
        "",
    ]
    md = "\n".join(lines)
    (RESULTS / "spsc_bench.md").write_text(md, encoding="utf-8")
    print(md)
    return 0


if __name__ == "__main__":
    sys.exit(main())
