#!/usr/bin/env python3
"""Run the V3 data-plane matrix between R770-1 and R770-2.

The script records the installed network state and launches only the benchmark
binary. It does not change MTU, rings, queues, TCP sysctls, CPU affinity,
pacing, or process limits.
"""
import argparse
import json
import os
from pathlib import Path
import selectors
import shlex
import subprocess
import sys
import time


HOSTS = {
    "r770-1": {"ip": "192.168.100.1"},
    "r770-2": {"ip": "192.168.100.2"},
}
PATH = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
SNAPSHOT = (
    "hostname; date -Is; "
    "ip -brief addr show dev eno17095np0; "
    "ip route get 192.168.100.1; ip route get 192.168.100.2; "
    "ethtool -g eno17095np0 2>&1; "
    "ethtool -k eno17095np0 2>&1 | "
    "grep -E 'generic-receive-offload|tcp-segmentation-offload|generic-segmentation-offload|large-receive-offload' || true; "
    "sysctl net.ipv4.tcp_congestion_control net.ipv4.tcp_rmem net.ipv4.tcp_wmem"
)


def run_capture(host, command):
    if host == "local":
        return subprocess.run(["bash", "-lc", command], text=True,
                              capture_output=True, check=False)
    return subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=7",
                           host, command], text=True, capture_output=True, check=False)


def shell_command(binary, role, local_ip, peer_ip, port, lanes, size, mode, root):
    values = [binary, role, local_ip, peer_ip, str(port), str(lanes), str(size), mode, root]
    return "env -i PATH=" + shlex.quote(PATH) + " " + " ".join(shlex.quote(v) for v in values)


def start(host, command):
    if host == "local":
        argv = ["bash", "-lc", command]
    else:
        argv = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=7", host, command]
    return subprocess.Popen(argv, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, bufsize=1)


def wait_ready(process, timeout=60):
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    deadline = time.monotonic() + timeout
    lines = []
    while time.monotonic() < deadline:
        events = selector.select(max(0, deadline - time.monotonic()))
        if not events:
            break
        line = process.stdout.readline()
        if not line:
            break
        lines.append(line)
        if line.strip() == "READY":
            selector.close()
            return lines
    selector.close()
    raise RuntimeError("sender did not become ready: " + "".join(lines) +
                       process.stderr.read())


def stop(process):
    if process.poll() is None:
        process.kill()
    try:
        process.communicate(timeout=10)
    except subprocess.TimeoutExpired:
        process.kill()
        process.communicate(timeout=10)


def json_line(output):
    for line in reversed(output.splitlines()):
        try:
            return json.loads(line)
        except json.JSONDecodeError:
            continue
    raise RuntimeError("no JSON result in output: " + output[-2000:])


def run_case(binary, sender_host, receiver_host, mode, lanes, size, port, record):
    sender_ip = HOSTS[sender_host]["ip"]
    receiver_ip = HOSTS[receiver_host]["ip"]
    sender_root = f"/dev/shm/cpnetflux-v3-cross-{port}-send"
    receiver_root = f"/dev/shm/cpnetflux-v3-cross-{port}-recv"
    for host, path in ((sender_host, sender_root), (receiver_host, receiver_root)):
        command = f"rm -rf {shlex.quote(path)} && mkdir -m 700 {shlex.quote(path)}"
        if host == "r770-1":
            command = f"rm -rf {shlex.quote(path)} && mkdir -m 700 {shlex.quote(path)}"
        result = run_capture("local" if host == "r770-1" else host, command)
        if result.returncode:
            raise RuntimeError(f"prepare {host}: {result.stderr}")
    sender_command = shell_command(binary, "send", sender_ip, receiver_ip,
                                   port, lanes, size, mode, sender_root)
    receiver_command = shell_command(binary, "receive", receiver_ip, sender_ip,
                                     port, lanes, size, mode, receiver_root)
    sender = start("local" if sender_host == "r770-1" else sender_host, sender_command)
    receiver = None
    try:
        ready = wait_ready(sender)
        receiver = start("local" if receiver_host == "r770-1" else receiver_host, receiver_command)
        receiver_out, receiver_err = receiver.communicate(timeout=240)
        sender_out, sender_err = sender.communicate(timeout=30)
        if receiver.returncode or sender.returncode:
            raise RuntimeError(
                f"case failed mode={mode} {sender_host}->{receiver_host}\n"
                f"sender rc={sender.returncode} out={sender_out[-2000:]} err={sender_err[-2000:]}\n"
                f"receiver rc={receiver.returncode} out={receiver_out[-2000:]} err={receiver_err[-2000:]}")
        sent = json_line("".join(ready) + sender_out)
        received = json_line(receiver_out)
        if sent["sha256"] != received["sha256"] or sent["bytes"] != size or received["bytes"] != size:
            raise RuntimeError(f"integrity mismatch: {sent} / {received}")
        row = {
            "mode": mode, "sender": sender_host, "receiver": receiver_host,
            "lanes": lanes, "bytes": size, "send": sent, "receive": received,
        }
        record.write_text(record.read_text() + json.dumps(row, sort_keys=True) + "\n")
        return row
    finally:
        if receiver is not None:
            stop(receiver)
        stop(sender)
        for host, path in ((sender_host, sender_root), (receiver_host, receiver_root)):
            run_capture("local" if host == "r770-1" else host, f"rm -rf {shlex.quote(path)}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--size", type=int, default=8 * 1024**3)
    parser.add_argument("--lanes", type=int, default=8)
    parser.add_argument("--lane-list", nargs="+", type=int, help="run a different lane count per case")
    parser.add_argument("--repeats", type=int, default=1)
    parser.add_argument("--start-port", type=int, default=49100)
    parser.add_argument("--modes", nargs="+", default=["mm", "cold", "mf", "ff"])
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    record = args.out / "results.jsonl"
    record.write_text("")
    for host in ("r770-1", "r770-2"):
        result = run_capture("local" if host == "r770-1" else host, SNAPSHOT)
        (args.out / f"{host}.snapshot").write_text(result.stdout + result.stderr)
        if result.returncode:
            raise SystemExit(f"snapshot failed on {host}: {result.stderr}")
    case = 0
    lane_values = args.lane_list or [args.lanes]
    for repeat in range(args.repeats):
        for lanes in lane_values:
            for sender, receiver in (("r770-1", "r770-2"), ("r770-2", "r770-1")):
                for mode in args.modes:
                    port = args.start_port + case
                    case += 1
                    print(f"RUN repeat={repeat} lanes={lanes} {sender}->{receiver} mode={mode} port={port}", flush=True)
                    run_case(args.binary, sender, receiver, mode, lanes, args.size,
                             port, record)
    for host in ("r770-1", "r770-2"):
        result = run_capture("local" if host == "r770-1" else host, SNAPSHOT)
        (args.out / f"{host}.snapshot.after").write_text(result.stdout + result.stderr)
    print(json.dumps({"cases": case, "record": str(record), "network_changes": False}))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(str(error), file=sys.stderr)
        raise
