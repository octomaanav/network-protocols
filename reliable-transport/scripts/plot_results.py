#!/usr/bin/env python3
"""Plot benchmark results, one image per scenario comparing all protocols."""
import json
import os

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
RESULTS_DIR = os.path.join(ROOT_DIR, "benchmarks", "results")
PLOTS_DIR = os.path.join(ROOT_DIR, "benchmarks", "plots")

PROTOCOLS = [
    ("gbn", "Go-Back-N", "#8a8a85", "o"),
    ("sr", "Selective Repeat", "#7fb0ea", "s"),
    ("sr_fast", "Selective Repeat + fast retransmit", "#1f5fb0", "^"),
]

SCENARIOS = [
    ("loss", "loss", "Packet loss (%)", "50 ms one-way delay, window 20"),
    ("delay", "delay_ms", "One-way delay (ms)", "1% loss, window 20"),
    ("window", "win", "Window size (packets)", "1% loss, 50 ms one-way delay"),
]


def load(mode):
    with open(os.path.join(RESULTS_DIR, mode + ".jsonl"), encoding="utf-8") as f:
        return [json.loads(line) for line in f if line.strip()]


def main():
    os.makedirs(PLOTS_DIR, exist_ok=True)
    results = {mode: load(mode) for mode, _, _, _ in PROTOCOLS}

    for scenario, key, xlabel, conditions in SCENARIOS:
        fig, (left, right) = plt.subplots(1, 2, figsize=(10, 4))
        for mode, label, color, marker in PROTOCOLS:
            rows = [r for r in results[mode] if r["scenario"] == scenario]
            rows.sort(key=lambda r: r[key])
            scale = 100 if key == "loss" else 1
            xs = [r[key] * scale for r in rows]
            left.plot(xs, [r["goodput_kbps"] for r in rows], color=color, marker=marker, label=label)
            right.plot(xs, [r["retx_rate"] * 100 for r in rows], color=color, marker=marker, label=label)

        left.set_title("Goodput (kbps)")
        right.set_title("Retransmitted packets (%)")
        for ax in (left, right):
            ax.set_xlabel(xlabel)
            ax.set_ylim(bottom=0)
            ax.grid(True, alpha=0.25)
            ax.spines[["top", "right"]].set_visible(False)
        handles, labels = left.get_legend_handles_labels()
        fig.legend(handles, labels, loc="lower center", ncol=3, frameon=False)
        fig.suptitle(f"300 KB transfer over a 1.5 Mbps link: {conditions}", fontsize=11)
        fig.tight_layout(rect=(0, 0.07, 1, 1))
        path = os.path.join(PLOTS_DIR, scenario + ".png")
        fig.savefig(path, dpi=150)
        plt.close(fig)
        print(os.path.relpath(path, ROOT_DIR))


if __name__ == "__main__":
    main()
