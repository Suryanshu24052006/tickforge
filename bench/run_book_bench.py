#!/usr/bin/env python3
"""Run book_bench and write the results table used in the README.

Usage:
    python bench/run_book_bench.py --binary build/bench/book_bench [--reps 10]

Writes:
    bench/results/book_bench.json   raw Google Benchmark output (not committed)
    bench/results/book_bench.md     the table + machine context (committed, quoted in README)

Each case is repeated --reps times; the table reports the median and the coefficient of
variation (stddev / mean), so a noisy run is visible instead of hidden.
"""

import argparse
import json
import platform
import subprocess
import sys
from pathlib import Path

RESULTS = Path(__file__).resolve().parent / "results"


def cpu_name() -> str:
    """Human-readable CPU model; platform.processor() is often just 'x86_64'."""
    try:
        if platform.system() == "Linux":
            for line in Path("/proc/cpuinfo").read_text().splitlines():
                if line.startswith("model name"):
                    return line.split(":", 1)[1].strip()
        if platform.system() == "Windows":
            out = subprocess.run(
                ["powershell", "-NoProfile", "-Command", "(Get-CimInstance Win32_Processor).Name"],
                capture_output=True, text=True, check=True,
            )
            return out.stdout.strip()
        if platform.system() == "Darwin":
            out = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"],
                                 capture_output=True, text=True, check=True)
            return out.stdout.strip()
    except (OSError, subprocess.SubprocessError):
        pass
    return platform.processor() or platform.machine()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", required=True)
    ap.add_argument("--reps", type=int, default=10)
    args = ap.parse_args()

    RESULTS.mkdir(exist_ok=True)
    raw = RESULTS / "book_bench.json"
    subprocess.run(
        [
            args.binary,
            f"--benchmark_repetitions={args.reps}",
            "--benchmark_report_aggregates_only=true",
            "--benchmark_format=json",
            f"--benchmark_out={raw}",
            "--benchmark_out_format=json",
        ],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    data = json.loads(raw.read_text())

    rows = {}
    for b in data["benchmarks"]:
        name = b["run_name"]  # e.g. BM_Replay<MapBook>/wide:1
        book = name.split("<")[1].split(">")[0]
        dist = "wide" if name.endswith(":1") else "narrow"
        entry = rows.setdefault((dist, book), {})
        agg = b["aggregate_name"]
        if agg in ("median", "mean", "stddev"):
            entry[agg + "_ms"] = b["real_time"]  # per iteration (1M requests)
            if agg == "median":
                entry["median"] = 1e9 / b["items_per_second"]  # ns per request

    ctx = data["context"]
    lines = [
        "| Prices | Book | Median ns/request | Requests/s (M) | CV | Speed-up vs MapBook |",
        "|---|---|---:|---:|---:|---:|",
    ]
    for dist in ("narrow", "wide"):
        base = rows[(dist, "MapBook")]["median"]
        for book in ("MapBook", "FlatBook"):
            r = rows[(dist, book)]
            cv = r["stddev_ms"] / r["mean_ms"] if r.get("mean_ms") else float("nan")
            lines.append(
                f"| {dist} | {book} | {r['median']:.1f} | {1e3 / r['median']:.1f} | "
                f"{cv:.1%} | {base / r['median']:.2f}x |"
            )

    caches = ", ".join(
        f"L{c['level']}{'d' if c['type'] == 'Data' else ('i' if c['type'] == 'Instruction' else '')} "
        f"{c['size'] // 1024} KiB"
        for c in ctx.get("caches", [])
    )
    md = "\n".join(
        [
            "# book_bench results",
            "",
            *lines,
            "",
            f"- Machine: {cpu_name()}, {ctx['num_cpus']} logical CPUs "
            f"@ {ctx['mhz_per_cpu']} MHz; caches: {caches}",
            f"- OS: {platform.system()} {platform.release()}; build: {ctx.get('library_build_type', '?')}",
            f"- Method: {args.reps} repetitions, 1,000,000 requests each, median reported. "
            "Not core-pinned; frequency scaling not disabled. Throughput only, no percentiles.",
            "",
        ]
    )
    (RESULTS / "book_bench.md").write_text(md, encoding="utf-8")
    print(md)
    return 0


if __name__ == "__main__":
    sys.exit(main())
