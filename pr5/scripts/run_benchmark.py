#!/usr/bin/env python3
"""Measure the serial baseline and Fox on square grids; write CSV results."""

import argparse
import csv
import math
from pathlib import Path
import statistics
import subprocess

ROOT = Path(__file__).resolve().parents[2]


def run(binary, m, p, repetitions, slots):
    oversubscribed = p > slots
    flags = ["--use-hwthread-cpus", "--oversubscribe", "--bind-to", "none"] if oversubscribed else [
        "--use-hwthread-cpus", "--bind-to", "hwthread"]
    mode = "seq" if p == 1 else "fox"
    command = ["mpirun", *flags, "-np", str(p), str(binary), mode,
               "--bench", str(m), str(repetitions)]
    result = subprocess.run(command, capture_output=True, text=True, timeout=300)
    if result.returncode:
        raise RuntimeError(f"{' '.join(command)}\n{result.stderr}")
    rows = list(csv.reader(result.stdout.splitlines()))
    if len(rows) != repetitions:
        raise RuntimeError(f"Expected {repetitions} samples for m={m}, p={p}")
    for trial, row in enumerate(rows, 1):
        if len(row) != 6 or tuple(map(int, row[:3])) != (m, p, trial):
            raise RuntimeError(f"Unexpected benchmark output: {row}")
        total, kernel = map(float, row[3:5])
        if not (math.isfinite(total) and 0 < kernel <= total):
            raise RuntimeError(f"Invalid timing: {row}")
    return rows, int(oversubscribed)


def write_csv(path, columns, rows):
    with path.open("w", newline="", encoding="utf-8") as file:
        writer = csv.writer(file, lineterminator="\n")
        writer.writerow(columns)
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/pr5-release/matrix_fox")
    parser.add_argument("--sizes", nargs="+", type=int, default=[10, 50, 100, 200, 500, 1000, 2000])
    parser.add_argument("--processes", nargs="+", type=int, default=[1, 4, 9, 16])
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--slots", type=int, required=True, help="Available hardware thread slots")
    parser.add_argument("--output-dir", type=Path, default=ROOT / "pr5/results")
    args = parser.parse_args()
    processes = sorted(set(args.processes))
    if args.repetitions < 1 or args.slots < 1 or min(args.sizes) < 1:
        parser.error("Sizes, repetitions and slots must be positive")
    if processes[0] != 1 or any(math.isqrt(p) ** 2 != p for p in processes):
        parser.error("Include one process and use only positive square process counts")
    binary = args.binary.resolve()
    if not binary.is_file():
        parser.error(f"Build matrix_fox first: {binary}")

    raw, summary = [], []
    print("   m   p     median, ms     core, ms    speedup   efficiency", flush=True)
    for m in sorted(set(args.sizes)):
        for p in processes:
            rows, oversubscribed = run(binary, m, p, args.repetitions, args.slots)
            times = [float(row[3]) * 1000 for row in rows]
            kernels = [float(row[4]) * 1000 for row in rows]
            median = statistics.median(times)
            kernel = statistics.median(kernels)
            if p == 1:
                baseline, expected_hash = median, rows[0][5]
            if any(row[5] != expected_hash for row in rows):
                raise RuntimeError(f"Result differs from sequential reference at m={m}, p={p}")
            q = math.isqrt(p)
            padded = ((m + q - 1) // q) * q
            ideal = baseline * (padded / m) ** 3 / p
            speedup = baseline / median
            raw.extend((*row, oversubscribed) for row in rows)
            summary.append((m, p, padded, min(times), median, max(times), kernel,
                            ideal, speedup, speedup / p, median / baseline,
                            oversubscribed, expected_hash))
            print(f"{m:4d} {p:3d} {median:14.6f} {kernel:12.6f} {speedup:10.4f} "
                  f"{speedup / p:12.4f}", flush=True)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    write_csv(args.output_dir / "matrix_fox_raw.csv",
              ("m", "p", "trial", "total_s", "kernel_s", "checksum", "oversubscribed"), raw)
    write_csv(args.output_dir / "matrix_fox_summary.csv",
              ("m", "p", "padded", "min_ms", "median_ms", "max_ms", "kernel_ms",
               "ideal_ms", "speedup", "efficiency", "slowdown", "oversubscribed", "checksum"), summary)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        raise SystemExit(str(error))
