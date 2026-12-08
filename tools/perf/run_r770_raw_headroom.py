#!/usr/bin/env python3
"""Measure R770 raw TCP headroom with one independently bound flow per RSS queue."""

import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import time

import r770_tcp_diag as diag
import run_r770_receive_cost as rx
from diagnostics.cpnetflux_rss_queue_control_66 import rss

ROOT = Path("/home/Su/experiments/CPNetFlux")
REPO = Path(__file__).resolve().parents[2]
OUT_NAME = "2026-12-08-r770-45g-network"
HOSTS = (1, 2)
PORTS = tuple(range(46370, 46378))
IP = {node: f"192.168.100.{node}" for node in HOSTS}
APP_CPUS = {1: tuple(range(10, 16)), 2: tuple(range(20, 32, 2))}
EIGHT_APP_CPUS = {1: (0, 1, *APP_CPUS[1]), 2: (0, 2, *APP_CPUS[2])}
BASE_RATE_ERROR = 0.01
EIGHT_BASELINE_FQ_BITS_PER_SECOND = 850_000_000 * 8


def output(args):
    return subprocess.check_output(args, text=True, timeout=8)


def preflight(host):
    interface = Path("/sys/class/net") / rx.IFACE
    identity = rx.identity()
    config = rss.parse(identity["nic"]["rss"])
    fields = [
        line.strip() for line in identity["rss_fields"].splitlines() if line.strip()
    ]
    if fields[1:] != ["IP SA", "IP DA", "L4 bytes 0 & 1 [TCP/UDP src port]",
                      "L4 bytes 2 & 3 [TCP/UDP dst port]"]:
        raise RuntimeError("RSS IPv4 TCP four-tuple fields changed")
    if any(port in direct_ports() for port in PORTS):
        raise RuntimeError("test port occupied")
    layout = {}
    for line in output(["lscpu", "-p=CPU,NODE,SOCKET,CORE"]).splitlines():
        if not line.startswith("#"):
            cpu, node, socket, core = map(int, line.split(","))
            layout[cpu] = (node, socket, core)
    irq_cpus = {}
    pci = (interface / "device").resolve().name
    interrupts = Path("/proc/interrupts").read_text().splitlines()
    for queue in range(2, 10):
        suffix = f"mlx5_comp{queue}@pci:{pci}"
        irq, = [line.split(":", 1)[0].strip() for line in interrupts if line.endswith(suffix)]
        affinity = (Path("/proc/irq") / irq / "effective_affinity_list").read_text().strip()
        rps = (interface / "queues" / f"rx-{queue}" / "rps_cpus").read_text()
        if int(rps.replace(",", ""), 16):
            raise RuntimeError(f"queue {queue} has active RPS")
        irq_cpus[queue] = int(affinity)
    app = {layout[cpu] for cpu in EIGHT_APP_CPUS[host]}
    irq_cores = {layout[cpu] for cpu in irq_cpus.values()}
    numa = int((interface / "device" / "numa_node").read_text())
    if (app & irq_cores or len(app) != len(PORTS) or len(irq_cores) != len(PORTS)
            or not all(item[0] == numa for item in app | irq_cores)):
        raise RuntimeError("network and application CPU groups no longer match the plan")
    return {"commit": output(["git", "-C", str(REPO), "rev-parse", "HEAD"]).strip(),
            "binaries": output(["sha256sum", *(str(REPO / "build" / name) for name in (
                "cpnetflux-gridftp-server", "cpnetflux-tree-download-client",
                "cpnetflux-tree-upload-client"))]).splitlines(),
            "identity": identity, "rss": config, "irq_cpus": irq_cpus,
            "app_cpus": APP_CPUS[host], "eight_app_cpus": EIGHT_APP_CPUS[host],
            "iperf": output(["iperf3", "--version"]).splitlines()[0],
            "iperf_sha256": output(["sha256sum", "/usr/bin/iperf3"]).split()[0],
            "diag_selftest": diag.loopback_destroy_selftest()}


def direct_ports():
    text = output(["ss", "-Hln", "sport", ">=", f":{PORTS[0]}",
                   "and", "sport", "<=", f":{PORTS[-1]}"])
    return {int(item) for item in re.findall(r":(4637[0-7])\b", text)}


def direct_sockets(observer):
    return [row for row in observer.snapshot() if diag.is_tcp_flow_socket(row)
            and {row["local_ip"], row["peer_ip"]} == diag.DIRECT_IPS]


def idle():
    with closing(diag.SocketDiagObserver()) as observer:
        before = rx.snapshot()
        rows = direct_sockets(observer)
        time.sleep(1)
        after = rx.snapshot()
        rows.extend(direct_sockets(observer))
        rows.extend(row for row in observer.drain_destroy_events()
                    if {row["local_ip"], row["peer_ip"]} == diag.DIRECT_IPS)
    changes = rx.changes(before["counters"], after["counters"])
    if rows or any(changes.values()):
        raise RuntimeError(f"direct link occupied or NIC count changed: {changes}, {len(rows)} sockets")
    return changes


def launch(host, role, case, folder, children):
    local = IP[host]
    cpus = EIGHT_APP_CPUS if case.get("match_v3_cpus") else APP_CPUS
    for index, (queue, port, client_port) in enumerate(case["lanes"]):
        command = ["taskset", "-c", ",".join(map(str, cpus[host])), "iperf3",
                   "-B", local, "-p", str(port), "-J", "-i", "0.1"]
        if role == "receive":
            command += ["-s", "-1"]
        else:
            per_lane = round(case["gbps"] * 1e9 / len(case["lanes"]))
            command += ["-c", IP[3 - host], "--cport", str(client_port), "-l", "256K",
                        "-w", "1M", "-b", str(per_lane), "--pacing-timer", "175",
                        "-O", "1", "-t", str(case["seconds"])]
            if case["socket_bps"]:
                command += ["--fq-rate", str(case["socket_bps"])]
        stem = folder / f"lane-{index}-q{queue}"
        with stem.with_suffix(".json").open("xb") as log, stem.with_suffix(".stderr").open("xb") as err:
            children.append(subprocess.Popen(command, stdout=log, stderr=err))


def ingress_snapshot():
    mlx = rx.network.parse_ethtool(output(["ethtool", "-S", rx.IFACE]))
    softnet = [line.split() for line in Path("/proc/net/softnet_stat").read_text().splitlines()]
    return {
        "mlx": {key: value for key, value in mlx.items()
                if re.match(r"(?:rx|tx)_prio\d+_|rx_global_pause|rx_buffer_passed_thres_phy|"
                            r"rx\d+_(?:wqe_err|buff_alloc_err|pp_alloc_(?:empty|refill))", key)},
        "softnet": {cpu: {key: int(row[index], 16) for index, key in
                         enumerate(("processed", "dropped", "time_squeeze"))}
                    for cpu, row in enumerate(softnet)},
        "net_rx": [int(value) for line in Path("/proc/softirqs").read_text().splitlines()
                   if line.lstrip().startswith("NET_RX:") for value in line.split()[1:]],
    }


def capture(host, role, case, folder):
    ports = {lane[1] for lane in case["lanes"]}
    children = []
    terminal, foreign, first_retrans = [], set(), {}
    with closing(diag.SocketDiagObserver()) as observer:
        ingress_before = ingress_snapshot()
        before = rx.snapshot()
        before_ns = time.monotonic_ns()
        try:
            launch(host, role, case, folder, children)
            deadline = time.monotonic() + case["seconds"] + 14
            if role == "receive":
                while direct_ports() != ports:
                    if any(p.poll() is not None for p in children) or time.monotonic() >= deadline:
                        raise RuntimeError("iperf3 listeners did not become ready")
                    time.sleep(0.02)
                print("ready", flush=True)
            else:
                print("running", flush=True)
            while True:
                for row in (*direct_sockets(observer), *observer.drain_destroy_events()):
                    if {row["local_ip"], row["peer_ip"]} != diag.DIRECT_IPS:
                        continue
                    if not {row["local_port"], row["peer_port"]} & ports:
                        foreign.add(diag.socket_key(row))
                    else:
                        if row.get("retrans_total"):
                            first_retrans.setdefault(diag.socket_key(row), row)
                        if row.get("source") == "destroy_event":
                            terminal.append(row)
                if not any(p.poll() is None for p in children):
                    # FIN and multicast notifications may arrive after iperf3 exits.
                    if deadline > time.monotonic() + 0.5:
                        deadline = time.monotonic() + 0.5
                if time.monotonic() >= deadline:
                    if any(p.poll() is None for p in children):
                        raise RuntimeError("iperf3 completion deadline expired")
                    break
                time.sleep(0.025)
        finally:
            for process in children:
                if process.poll() is None:
                    process.terminate()
            for process in children:
                try:
                    process.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=2)
        after_ns = time.monotonic_ns()
        after = rx.snapshot()
        ingress_after = ingress_snapshot()
    streams = [json.loads(path.read_text()) for path in sorted(folder.glob("lane-*.json"))]
    return {"before": before, "after": after, "terminal": terminal,
            "foreign": sorted(map(str, foreign)), "streams": streams,
            "ingress_before": ingress_before, "ingress_after": ingress_after,
            "capture_span_seconds": (after_ns - before_ns) * 1e-9,
            "first_retrans": list(first_retrans.values()),
            "returns": [p.returncode for p in children], "listeners": sorted(direct_ports())}


def remote_argv(host, *args):
    child = ["python3", "-B", str(Path(__file__).resolve()), "node", str(host), *map(str, args)]
    if host == 1:
        return child
    return ["ssh", "-n", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5",
            "r770-2", shlex.join(child)]


def node_command(host, args):
    action, *values = args
    if action == "inspect":
        print(json.dumps(preflight(host)))
    elif action == "idle":
        print(json.dumps(idle()))
    else:
        role, name, item, raw = values
        case = json.loads(raw)
        folder = ROOT / name / f"r{host}-{item}"
        folder.parent.mkdir(mode=0o700, exist_ok=True)
        folder.mkdir(mode=0o700)
        receipt = capture(host, role, case, folder)
        (folder / "receipt.json").write_text(json.dumps(receipt) + "\n")
        print(json.dumps(receipt), flush=True)


def pick_ports(config, sender, receivers, case_index):
    used = set()
    lanes = []
    for queue, port in zip(receivers, PORTS):
        for client_port in range(24000 + 240 * case_index, 32000):
            if client_port not in used and rss.predict(
                    config, IP[sender], IP[3 - sender], client_port, port)["queue"] == queue:
                used.add(client_port)
                lanes.append((queue, port, client_port))
                break
        else:
            raise RuntimeError(f"no source port maps to queue {queue}")
    return lanes


def validate_control_terminals(case, reports):
    sender = case["sender"]
    receiver = 3 - sender
    errors = []
    for queue, port, data_port in case["lanes"]:
        controls = []
        for host in (sender, receiver):
            rows = []
            for row in reports[host]["terminal"]:
                if not diag.is_tcp_flow_socket(row):
                    continue
                port_pair = (row["local_port"], row["peer_port"])
                listener, client = port_pair if host == receiver else port_pair[::-1]
                if listener == port and client != data_port:
                    rows.append(row)
            if len(rows) != 1:
                errors.append(f"R{host} control socket terminal count {len(rows)} on q{queue}")
                continue
            row = rows[0]
            if (row["local_ip"], row["peer_ip"]) != (IP[host], IP[3 - host]):
                errors.append(f"R{host} control socket IP mismatch on q{queue}")
            controls.append((row["local_port"], row["peer_port"]))
        if len(controls) == 2 and controls[0] != controls[1][::-1]:
            errors.append(f"control socket tuples differ on q{queue}")
    return errors


def grade(case, reports):
    receiver = 3 - case["sender"]
    recv = reports[receiver]
    queue_packets = rx.changes(recv["before"]["rx_queue_packets"], recv["after"]["rx_queue_packets"])
    errors = validate_control_terminals(case, reports)
    for host, item in reports.items():
        violations, _ = rx.comparable(item["before"], item["after"], traffic=True)
        errors.extend(f"R{host} {reason}" for reason in violations)
        if item["before"]["pswpout"] != item["after"]["pswpout"]:
            errors.append(f"R{host} swapout")
        if item["listeners"] or item["foreign"] or any(item["returns"]):
            errors.append(f"R{host} listener, foreign traffic or child status failure")
        if len(item["streams"]) != len(case["lanes"]):
            errors.append(f"R{host} incomplete stream report")
        counts = [row.get("retrans_total") for row in item["terminal"] if diag.is_tcp_flow_socket(row)]
        if not counts or any(value != 0 for value in counts):
            errors.append(f"R{host} terminal TCP retransmission {counts}")
    rates, actual_packets = [], []
    receiver_starts, receiver_durations = [], []
    data_tuples = set()
    for (queue, port, client), item in zip(case["lanes"], recv["streams"]):
        connections = item.get("start", {}).get("connected", [])
        flow_stats = item.get("end", {}).get("sum_received", {})
        duration = flow_stats.get("seconds", 0)
        if (len(connections) != 1 or connections[0]["local_port"] != port or
                connections[0]["remote_port"] != client or duration < case["seconds"] - 0.2):
            errors.append(f"q{queue} receiver connection or timing mismatch")
        stamp = item.get("start", {}).get("timestamp", {}).get("timemillisecs")
        if isinstance(stamp, int):
            receiver_starts.append(stamp)
            receiver_durations.append(duration)
        else:
            errors.append(f"q{queue} missing receiver start timestamp")
        data_tuples.add((port, client))
        for host, report in reports.items():
            pair = (port, client) if host == receiver else (client, port)
            byte_key = "bytes_received" if host == receiver else "bytes_sent"
            matching = [row for row in report["terminal"]
                        if diag.is_tcp_flow_socket(row)
                        and (row["local_ip"], row["peer_ip"]) == (IP[host], IP[3 - host])
                        and (row["local_port"], row["peer_port"]) == pair
                        and (row.get(byte_key) or 0) >= 2**20]
            if len(matching) != 1:
                errors.append(f"R{host} data socket terminal count {len(matching)} on q{queue}")
        packets = queue_packets[f"rx{queue}_packets"]
        wire_bytes = flow_stats.get("bytes", 0)
        if not wire_bytes or packets * 1500 < wire_bytes * 0.85:
            errors.append(f"q{queue} missing expected RX packet volume")
        actual_packets.append(packets)
        rates.append(flow_stats.get("bits_per_second", 0) * 1e-9)
    start_skew_ms = max(receiver_starts) - min(receiver_starts) if receiver_starts else None
    if start_skew_ms is not None and start_skew_ms > 100:
        errors.append(f"receiver test starts differ by {start_skew_ms} ms")
    rate = sum(rates)
    if rate < case["gbps"] * (1 - BASE_RATE_ERROR):
        errors.append("actual TCP receive rate below 99% of target")
    if actual_packets and sum(actual_packets) < 0.98 * sum(queue_packets.values()):
        errors.append("unplanned queues account for more than 2% of RX packets")
    isolated = not any(item["listeners"] or item["foreign"] or any(item["returns"])
                       for item in reports.values())
    return {"rate_gbps": rate, "per_flow_gbps": rates, "queue_packets": queue_packets,
            "isolated": isolated,
            "receiver_start_skew_ms": start_skew_ms, "receiver_durations_seconds": receiver_durations,
            "data_tuples": sorted(data_tuples), "pass": not errors, "errors": errors}


def case_run(root, inventory, index, sender, gbps, count, seconds, socket_bps, source_port_case,
             *, match_v3_cpus=False):
    label = f"{index:02d}-r{sender}-{gbps:g}g-{count}flows-{seconds}s"
    case = {"sender": sender, "gbps": gbps, "seconds": seconds, "socket_bps": socket_bps,
            "match_v3_cpus": match_v3_cpus,
            "lanes": pick_ports(inventory[3 - sender]["rss"], sender, range(2, 2 + count), source_port_case)}
    case_path = root / f"{label}.json"
    print(label, flush=True)
    try:
        for host in HOSTS:
            idle_result = subprocess.run(remote_argv(host, "idle"), text=True, capture_output=True, timeout=8)
            if idle_result.returncode:
                raise RuntimeError(f"R{host} idle preflight failed: {idle_result.stderr.splitlines()[-1:]}")
        argv = lambda host, role: remote_argv(host, "transfer", role, root.name, label, json.dumps(case))
        with (root / f"{label}-recv.stderr").open("xb") as receiver_errors:
            receiver = subprocess.Popen(argv(3 - sender, "receive"), stdout=subprocess.PIPE,
                                        stderr=receiver_errors, text=True)
            try:
                if receiver.stdout.readline().strip() != "ready":
                    raise RuntimeError("receiver did not publish readiness")
                result = subprocess.run(argv(sender, "send"), capture_output=True, text=True,
                                        timeout=seconds + 22)
                remote, _ = receiver.communicate(timeout=10)
                if result.returncode or receiver.returncode:
                    raise RuntimeError(f"iperf coordinator exit codes {result.returncode}/{receiver.returncode}: "
                                       f"{result.stderr[-700:]}")
                ready, raw = result.stdout.split("\n", 1)
                if ready != "running":
                    raise RuntimeError("sender launcher did not start")
                reports = {sender: json.loads(raw), 3 - sender: json.loads(remote)}
            finally:
                if receiver.poll() is None:
                    try:
                        receiver.wait(timeout=seconds + 15)
                    except subprocess.TimeoutExpired:
                        receiver.terminate()
                        receiver.wait(timeout=5)
        row = grade(case, reports)
        row["reports"] = reports
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        row = {"pass": False, "errors": [str(exc)]}
    summary = {key: value for key, value in row.items() if key not in ("reports", "queue_packets")}
    case_path.write_text(json.dumps({**case, **row}, indent=2) + "\n")
    print(json.dumps(summary), flush=True)
    return row


def needs_queue_comparison(row):
    return not row["pass"] and row.get("isolated", False) and any(
        "rx_missed_errors" in error or "rx_out_of_buffer" in error or "terminal TCP retransmission" in error
        for error in row["errors"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("commit")
    parser.add_argument("receipt")
    cases = parser.add_mutually_exclusive_group()
    cases.add_argument("--smoke", action="store_true")
    cases.add_argument("--eight-46-abba", action="store_true")
    cases.add_argument("--single", nargs=4, metavar=("SENDER", "GBPS", "FLOWS", "SECONDS"))
    parser.add_argument("--socket-bps", type=int, default=0)
    args = parser.parse_args()
    if (not re.fullmatch(r"[0-9a-f]{40}", args.commit)
            or not re.fullmatch(OUT_NAME + r"-[a-z0-9-]+", args.receipt)):
        parser.error("expected fixed Git SHA and an independent R770 run ID")
    if args.eight_46_abba and args.socket_bps != EIGHT_BASELINE_FQ_BITS_PER_SECOND:
        parser.error("46 Gbps eight-lane baseline requires --socket-bps 6800000000 (850 MB/s)")
    inventory = {h: json.loads(output(remote_argv(h, "inspect"))) for h in HOSTS}
    original = inventory[1]
    if any(row["commit"] != args.commit or row["binaries"] != original["binaries"]
           or row["iperf"] != original["iperf"]
           or row["iperf_sha256"] != original["iperf_sha256"] for row in inventory.values()):
        raise RuntimeError("two-host git, runtime SHA or iperf build mismatch")
    root = ROOT / args.receipt
    root.mkdir(mode=0o700)
    (root / "preflight.json").write_text(json.dumps(inventory, indent=2) + "\n")
    idx = 0

    def run(sender, rate, flows=4, duration=8):
        nonlocal idx
        idx += 1
        # Smoke and formal runs may start back to back while data sockets are in TIME_WAIT.
        source_port_case = idx + 24 if args.smoke else idx
        return case_run(root, inventory, idx, sender, rate, flows, duration,
                        args.socket_bps, source_port_case, match_v3_cpus=args.eight_46_abba)

    if args.smoke:
        for h in HOSTS:
            run(h, 4, duration=2)
    elif args.eight_46_abba:
        short = {host: [] for host in HOSTS}
        for host in (1, 2, 2, 1):
            short[host].append(run(host, 46, flows=8))
        for host in HOSTS:
            if all(row["pass"] for row in short[host]):
                run(host, 46, flows=8, duration=30)
    elif args.single:
        h, r, n, t = args.single
        h, r, n, t = int(h), float(r), int(n), int(t)
        if h not in HOSTS or not 1 <= r <= 64 or n not in (4, 8) or not 1 <= t <= 60:
            parser.error("single-case scope outside R770 limits")
        run(h, r, n, t)
    else:
        short = {host: {rate: run(host, rate) for rate in (44, 46, 48)} for host in HOSTS}
        for host in HOSTS:
            for rate in (46, 48):
                if needs_queue_comparison(short[host][rate]):
                    short[host][rate]["eight_flow"] = run(host, rate, flows=8)
        for host in HOSTS:
            for rate in (48, 46, 44):
                sample = short[host][rate]
                if sample["pass"]:
                    sustained = run(host, rate, duration=30)
                    if sustained["pass"]:
                        break
                    if needs_queue_comparison(sustained) and rate >= 46:
                        if run(host, rate, flows=8, duration=30)["pass"]:
                            break
                elif sample.get("eight_flow", {}).get("pass") and run(host, rate, flows=8, duration=30)["pass"]:
                    break
    after = {h: json.loads(output(remote_argv(h, "inspect"))) for h in HOSTS}
    if any(after[h]["identity"] != inventory[h]["identity"] for h in HOSTS):
        raise RuntimeError("baseline network or service identity changed")
    (root / "postflight.json").write_text(json.dumps(after, indent=2) + "\n")


if __name__ == "__main__":
    if sys.argv[1:2] == ["node"]:
        node_command(int(sys.argv[2]), sys.argv[3:])
    else:
        main()
