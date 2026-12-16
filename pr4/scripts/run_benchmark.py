#!/usr/bin/env python3
"""Measure Cartesian topology creation and a sequential coordinate reference."""

import argparse
import csv
import itertools
import math
from pathlib import Path
import statistics
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]


def positive_int(value):
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("expected a positive integer")
    return number


def measure(command, field):
    try:
        run = subprocess.run(command, capture_output=True, text=True, timeout=120)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise RuntimeError(f"{' '.join(command)}: {error}") from error
    if run.returncode:
        raise RuntimeError(f"{' '.join(command)}\n{run.stderr.strip()}")

    prefix = field + "="
    lines = run.stdout.splitlines()
    if len(lines) != 1 or not lines[0].startswith(prefix):
        raise RuntimeError(f"expected {prefix} in output, received {run.stdout!r}")
    value = float(lines[0][len(prefix):])
    if not math.isfinite(value) or value <= 0:
        raise RuntimeError(f"invalid {field}: {value}")
    return value


def write_csv(path, header, rows):
    with path.open("w", newline="", encoding="utf-8") as output:
        writer = csv.writer(output)
        writer.writerow(header)
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/pr4-release/task4_benchmark")
    parser.add_argument("--processes", nargs="+", type=positive_int, default=[2, 4, 8, 16])
    parser.add_argument("--rows", nargs="+", type=positive_int, default=[2])
    parser.add_argument("--constructions", nargs="+", type=positive_int, default=[1, 100, 1000])
    parser.add_argument("--repetitions", type=positive_int, default=5)
    parser.add_argument("--oversubscribe", action="store_true",
                        help="allow more processes than available Open MPI slots")
    parser.add_argument("--output-dir", type=Path, default=ROOT / "pr4/results")
    args = parser.parse_args()
    binary = args.binary.resolve()
    if not binary.is_file():
        parser.error(f"build task4_benchmark first: {binary}")

    configurations = list(itertools.product(args.processes, args.rows, args.constructions))
    for k, n, _ in configurations:
        if n < 2 or k < n or k % n:
            parser.error(f"invalid grid: K={k}, N={n}; expected K >= N > 1 and K divisible by N")

    launcher = ["mpirun", "--use-hwthread-cpus"]
    if args.oversubscribe:
        launcher.append("--oversubscribe")
    print(f"Launcher: {' '.join(launcher)}", flush=True)
    print(f"One warm-up and {args.repetitions} measured runs per mode and configuration.",
          flush=True)
    print(f"{'K':>3} {'N':>3} {'L':>5} {'MPI, us':>12} {'SEQ, us':>12} {'Slowdown':>12}",
          flush=True)
    raw = []
    summary = []
    for k, n, count in configurations:
        mpi_command = [*launcher, "-np", str(k), str(binary), "mpi", str(n), str(count)]
        seq_command = [*launcher, "-np", "1", str(binary), "seq", str(k), str(n), str(count)]
        mpi_times = []
        seq_times = []
        for repeat in range(args.repetitions + 1):
            mpi_us = measure(mpi_command, "mpi_us")
            seq_us = measure(seq_command, "seq_us")
            if repeat == 0:
                continue
            mpi_times.append(mpi_us)
            seq_times.append(seq_us)
            raw.append((k, n, count, repeat, mpi_us, seq_us, int(args.oversubscribe)))

        mpi_median = statistics.median(mpi_times)
        seq_median = statistics.median(seq_times)
        speedup = seq_median / mpi_median
        slowdown = mpi_median / seq_median
        summary.append((k, n, count, args.repetitions, min(mpi_times), mpi_median,
                        max(mpi_times), min(seq_times), seq_median, max(seq_times),
                        mpi_median / count, speedup, slowdown, speedup / k,
                        int(args.oversubscribe)))
        print(f"{k:3d} {n:3d} {count:5d} {mpi_median:12.3f} {seq_median:12.6f} "
              f"{slowdown:12.2f}", flush=True)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    raw_path = args.output_dir / "task4_benchmark_raw.csv"
    summary_path = args.output_dir / "task4_benchmark_summary.csv"
    write_csv(raw_path, ("processes", "rows", "constructions", "repeat", "mpi_us", "seq_us",
                         "oversubscribe_allowed"), raw)
    write_csv(summary_path, ("processes", "rows", "constructions", "repetitions",
                             "mpi_min_us", "mpi_median_us", "mpi_max_us",
                             "seq_min_us", "seq_median_us", "seq_max_us",
                             "mpi_us_per_construction", "speedup", "slowdown", "efficiency",
                             "oversubscribe_allowed"), summary)
    print(f"Raw: {raw_path}")
    print(f"Summary: {summary_path}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError) as error:
        sys.exit(str(error))
