#!/usr/bin/env python3
"""Measure goodput and retransmissions over an emulated lossy link.

Runs every scenario (loss, delay and window size sweeps) for one protocol and
writes one JSON record per transfer to benchmarks/results/<mode>.jsonl.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

ROOT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
RESULTS_DIR = os.path.join(ROOT_DIR, "benchmarks", "results")

FILE_SIZE_BYTES = 307200
TIMEOUT_MS = 500
PROCESS_TIMEOUT_SEC = 60
RATE_KBPS = 1500

LOSS_VALUES = [0.00, 0.02, 0.04, 0.06, 0.08, 0.10]
DELAY_VALUES = [0, 25, 50, 75, 100, 125]
WIN_VALUES = [1, 10, 20, 30, 40, 50, 60, 70, 80]

BASE_LOSS = 0.01
BASE_DELAY = 50
BASE_WIN = 20

# Each transfer gets its own three ports, so transfers can run side by side.
BASE_PORT = 20000


def build_cases():
    # The window sweep comes first because window 1 is by far the slowest.
    cases = []
    for win in WIN_VALUES:
        cases.append(("window", BASE_LOSS, BASE_DELAY, win))
    for loss in LOSS_VALUES:
        cases.append(("loss", loss, BASE_DELAY, BASE_WIN))
    for delay in DELAY_VALUES:
        cases.append(("delay", BASE_LOSS, delay, BASE_WIN))
    return cases


def parse_stats(stdout_text):
    """The sender ends its output with KEY=VALUE lines."""
    stats = {}
    for line in stdout_text.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            stats[key.strip()] = value.strip()
    return stats


def wait_or_kill(process):
    """Return (exit code, stdout). A process that hangs counts as code 124."""
    try:
        out, _ = process.communicate(timeout=PROCESS_TIMEOUT_SEC)
        return process.returncode, out
    except subprocess.TimeoutExpired:
        process.kill()
        out, _ = process.communicate()
        return 124, out


def run_case(mode, index, case, payload):
    scenario, loss, delay_ms, win = case
    emulator_port = BASE_PORT + index * 3
    sender_port = emulator_port + 1
    receiver_port = emulator_port + 2
    protocol = "gbn" if mode == "gbn" else "sr"
    env = dict(os.environ, RELIABLE_EMU_PORT=str(emulator_port))

    with tempfile.TemporaryDirectory() as tmp:
        in_file = os.path.join(tmp, "in.bin")
        out_file = os.path.join(tmp, "out.bin")
        with open(in_file, "wb") as f:
            f.write(payload)

        emulator = subprocess.Popen([
            sys.executable, os.path.join(ROOT_DIR, "emulator.py"),
            "--port", str(emulator_port), "--loss", str(loss),
            "--delay_ms", str(delay_ms), "--rate_kbps", str(RATE_KBPS), "--seed", "1"])
        try:
            time.sleep(0.5)

            receiver_cmd = [
                os.path.join(ROOT_DIR, "receiver_" + protocol),
                "--listen", str(receiver_port), "--peer_ip", "127.0.0.1",
                "--peer_port", str(sender_port), "--out", out_file]
            if protocol == "sr":
                receiver_cmd += ["--win", str(win)]
            receiver = subprocess.Popen(receiver_cmd, env=env, stdout=subprocess.DEVNULL)
            time.sleep(0.1)

            sender_cmd = [
                os.path.join(ROOT_DIR, "sender_" + protocol),
                "--listen", str(sender_port), "--peer_ip", "127.0.0.1",
                "--peer_port", str(receiver_port), "--in", in_file,
                "--win", str(win), "--timeout", str(TIMEOUT_MS)]
            if mode == "sr_fast":
                sender_cmd.append("--fast_retx")
            sender = subprocess.Popen(sender_cmd, env=env, stdout=subprocess.PIPE, text=True)

            sender_rc, sender_out = wait_or_kill(sender)
            receiver_rc, _ = wait_or_kill(receiver)
        finally:
            emulator.kill()
            emulator.wait()

        with open(out_file, "rb") as f:
            intact = f.read() == payload

    stats = parse_stats(sender_out)
    sent = int(stats.get("DATA_SENT_PKTS", 0))
    resent = int(stats.get("DATA_RETX_PKTS", 0))
    return {
        "mode": mode,
        "scenario": scenario,
        "loss": loss,
        "delay_ms": delay_ms,
        "win": win,
        "timeout_ms": TIMEOUT_MS,
        "file_bytes": FILE_SIZE_BYTES,
        "rate_kbps": RATE_KBPS,
        "file_intact": intact and sender_rc == 0 and receiver_rc == 0,
        "goodput_kbps": float(stats.get("GOODPUT_KBPS", 0)),
        "data_sent": sent,
        "data_retx": resent,
        "retx_rate": resent / sent if sent else 0.0,
        "elapsed_ms": int(stats.get("ELAPSED_MS", 0)),
    }


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--mode", choices=["gbn", "sr", "sr_fast", "all"], default="all")
    p.add_argument("--jobs", type=int, default=6, help="transfers to run at once (default: 6)")
    args = p.parse_args()

    subprocess.run(["make", "-s"], cwd=ROOT_DIR, check=True)
    os.makedirs(RESULTS_DIR, exist_ok=True)

    modes = ["gbn", "sr", "sr_fast"] if args.mode == "all" else [args.mode]
    payload = os.urandom(FILE_SIZE_BYTES)
    jobs = []
    for mode in modes:
        for case in build_cases():
            jobs.append((mode, len(jobs), case, payload))

    with ThreadPoolExecutor(args.jobs) as pool:
        records = list(pool.map(lambda job: run_case(*job), jobs))

    for mode in modes:
        path = os.path.join(RESULTS_DIR, mode + ".jsonl")
        rows = [r for r in records if r["mode"] == mode]
        with open(path, "w", encoding="utf-8") as f:
            for row in rows:
                f.write(json.dumps(row) + "\n")
        intact = sum(r["file_intact"] for r in rows)
        print(f"{mode}: {intact}/{len(rows)} files intact -> {os.path.relpath(path, ROOT_DIR)}")

    if not all(r["file_intact"] for r in records):
        sys.exit(1)


if __name__ == "__main__":
    main()
