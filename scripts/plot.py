#!/usr/bin/env python3
"""plot.py - throughput vs. packet-loss-rate graph for the BLAST report.

Reads results.csv produced by run_tests.sh:
    loss_rate,run,elapsed_s,mbps,sent,dropped,recv,retrans,sha_ok
and results_avg.csv (per-loss mean MB/s, also from run_tests.sh).

Usage:  python3 plot.py        -> throughput_vs_loss.png
"""
import csv
import sys

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt


def load_avg(path="results_avg.csv"):
    xs, ys = [], []
    with open(path) as f:
        for row in csv.reader(f):
            if row:
                xs.append(float(row[0]) * 100.0)   # loss fraction -> %
                ys.append(float(row[1]))
    return xs, ys


def load_raw(path="results.csv"):
    xs, ys = [], []
    with open(path) as f:
        for row in csv.DictReader(f):
            xs.append(float(row["loss_rate"]) * 100.0)
            ys.append(float(row["mbps"]))
    return xs, ys


def main():
    try:
        xa, ya = load_avg()
    except FileNotFoundError:
        sys.exit("results_avg.csv not found - run run_tests.sh first")
    xr, yr = load_raw()

    fig, ax = plt.subplots(figsize=(9, 5.4), dpi=100)
    ax.plot(xr, yr, "o", ms=4, alpha=0.35, color="tab:blue",
            label="individual runs")
    ax.plot(xa, ya, "-s", ms=7, lw=2, color="tab:red",
            label="mean throughput")
    ax.set_xlabel("packet loss rate (%)")
    ax.set_ylabel("throughput (MB/s)")
    ax.set_title("BLAST throughput vs. packet loss rate")
    ax.set_xlim(-0.5, max(xa + [30]) + 0.5)
    ax.grid(True, alpha=0.3)
    ax.legend()
    fig.tight_layout()
    fig.savefig("throughput_vs_loss.png")
    print("wrote throughput_vs_loss.png")


if __name__ == "__main__":
    main()
