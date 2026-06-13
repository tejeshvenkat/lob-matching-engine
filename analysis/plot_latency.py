#!/usr/bin/env python3
"""Plot bench_book / bench_baseline latency percentiles.

NON-CORE TOOLING. This is the only Python in the project and the only place
matplotlib is used; the engine itself has zero third-party dependencies. The
benchmarks write a CSV with --csv <path>; this script renders it to a PNG.

Usage:
    python analysis/plot_latency.py build/msvc-release/bench_results.csv out.png

CSV columns: label, op, count, p50, p90, p99, p999, max  (latencies in ns).
"""
from __future__ import annotations

import csv
import sys
from collections import defaultdict

try:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
except ImportError:
    sys.exit("matplotlib is required for plotting (pip install matplotlib); "
             "it is NOT a dependency of the engine itself.")

PCTILES = ["p50", "p90", "p99", "p99.9"]


def load(path: str) -> dict[str, dict[str, list[float]]]:
    # label -> op -> [p50, p90, p99, p999] in nanoseconds
    rows: dict[str, dict[str, list[float]]] = defaultdict(dict)
    with open(path, newline="") as f:
        for r in csv.reader(f):
            if len(r) < 7:
                continue
            label, op = r[0], r[1]
            rows[label][op] = [float(r[3]), float(r[4]), float(r[5]), float(r[6])]
    return rows


def main() -> None:
    src = sys.argv[1] if len(sys.argv) > 1 else "bench_results.csv"
    out = sys.argv[2] if len(sys.argv) > 2 else "latency.png"
    data = load(src)
    if not data:
        sys.exit(f"no rows parsed from {src}")

    ops = ["add", "cancel", "cross"]
    fig, axes = plt.subplots(1, len(ops), figsize=(13, 4.5), sharey=True)
    x = range(len(PCTILES))
    for ax, op in zip(axes, ops):
        for label, by_op in data.items():
            if op in by_op:
                ax.plot(x, by_op[op], marker="o", label=label)
        ax.set_title(f"{op} latency")
        ax.set_xticks(list(x))
        ax.set_xticklabels(PCTILES)
        ax.set_yscale("log")
        ax.grid(True, which="both", ls=":", alpha=0.4)
        ax.set_xlabel("percentile")
    axes[0].set_ylabel("latency (ns, log scale)")
    axes[-1].legend(fontsize=8, loc="upper left")
    fig.suptitle("Order-book latency: array+bitmap vs std::map baseline")
    fig.tight_layout()
    fig.savefig(out, dpi=130)
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
