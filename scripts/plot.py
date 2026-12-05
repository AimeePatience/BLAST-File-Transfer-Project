#!/usr/bin/env python3
"""plot.py - throughput vs. packet-loss-rate graph for the BLAST report.

Reads results/results.csv (raw runs) and results/results_avg.csv
(loss_rate,mean,median,stddev,mean_retrans) written by run_tests.sh and
writes results/throughput_vs_loss.png. Paths are relative to the repo
root, so it can be run from anywhere:

    python3 scripts/plot.py
"""
import csv
import os
import sys

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RES = os.path.join(ROOT, "results")


def load_avg(path):
    rows = []
    with open(path) as f:
        for r in csv.reader(f):
            if r:
                rows.append([float(r[0]) * 100.0] + [float(x) for x in r[1:]])
    return rows


def load_raw(path):
    xs, ys = [], []
    with open(path) as f:
        for row in csv.DictReader(f):
            if row["sha_ok"] == "ok":
                xs.append(float(row["loss_rate"]) * 100.0)
                ys.append(float(row["mbps"]))
    return xs, ys


def main():
    avg_path = os.path.join(RES, "results_avg.csv")
    raw_path = os.path.join(RES, "results.csv")
    if not (os.path.exists(avg_path) and os.path.exists(raw_path)):
        sys.exit("results missing - run scripts/run_tests.sh first")
    rows = load_avg(avg_path)
    xr, yr = load_raw(raw_path)
    xs = [r[0] for r in rows]
    med = [r[2] for r in rows]
    sd = [r[3] for r in rows]
    retr = [r[4] for r in rows]

    fig, (ax, ax2) = plt.subplots(1, 2, figsize=(12, 5), dpi=100)
    ax.plot(xr, yr, "o", ms=4, alpha=0.35, color="tab:blue", label="individual runs")
    ax.errorbar(xs, med, yerr=sd, fmt="-s", ms=6, lw=2, capsize=3,
                color="tab:red", label="median (error bar = std dev)")
    ax.set_yscale("log")
    ax.set_xlabel("packet loss rate (%)")
    ax.set_ylabel("throughput (MB/s, log scale)")
    ax.set_title("BLAST throughput vs. packet loss")
    ax.grid(True, which="both", alpha=0.3)
    ax.legend()

    ax2.plot(xs, retr, "-o", color="tab:green")
    ax2.set_xlabel("packet loss rate (%)")
    ax2.set_ylabel("mean IS_BLAST_OVER / FILE_HDR retransmits per transfer")
    ax2.set_title("Recovery effort vs. packet loss")
    ax2.grid(True, alpha=0.3)

    fig.tight_layout()
    out = os.path.join(RES, "throughput_vs_loss.png")
    fig.savefig(out)
    print("wrote", out)


if __name__ == "__main__":
    main()
