#!/usr/bin/env python3
"""Run the fixed eight-stream R770 control close experiment."""

from collections import Counter
from contextlib import ExitStack
import json
import os
from pathlib import Path
import re
import sys
import subprocess

import r770_drain_load as load
import run_r770_raw_headroom as raw

PREVIOUS = raw.ROOT / "2026-12-08-r770-45g-control-close-01"
EVIDENCE = "2026-12-08-r770-45g-drain-close"
sys.path.insert(0, str(PREVIOUS))
import observe


def capture_flow(logger, host, case):
    before = raw.rx.snapshot()
    ingress_before = raw.ingress_snapshot()
    with raw.closing(raw.diag.SocketDiagObserver()) as observer:
        result = (load.send if host == 1 else load.serve)(
            case, lambda: print("ready", file=logger, flush=True))
        terminal = []
        foreign = set()
        known = set()
        for _, listener, data, control in case["lanes"]:
            for source in (data, control):
                known.update({(source, listener), (listener, source)})
        deadline = load.time.monotonic() + .8
        while load.time.monotonic() < deadline:
            for row in (*raw.direct_sockets(observer), *observer.drain_destroy_events()):
                if {row["local_ip"], row["peer_ip"]} != raw.diag.DIRECT_IPS:
                    continue
                if (row["local_port"], row["peer_port"]) not in known:
                    foreign.add(raw.diag.socket_key(row))
                elif row["source"] == "destroy_event":
                    terminal.append(row)
            load.time.sleep(.02)
    return {"endpoint": result, "before": before, "after": raw.rx.snapshot(),
            "ingress_before": ingress_before, "ingress_after": raw.ingress_snapshot(),
            "terminal": terminal, "foreign": sorted(map(str, foreign)), "listeners": sorted(raw.direct_ports())}


def node(host, folder):
    case = json.loads(sys.argv[4])
    os.sched_setaffinity(0, raw.EIGHT_APP_CPUS[host])
    folder.mkdir(parents=True, exist_ok=True, mode=0o700)
    result = capture_flow(sys.stdout, host, case)
    observe.store(folder / f"r{host}-load.json", result)
    print(json.dumps(result), flush=True)


def observe_argv(host, folder, filter_text, trace, duration):
    return observe.on_host(host, "node", folder, filter_text, trace, duration)


def endpoints_grade(case, reports, inventory):
    lanes = case["lanes"]
    errors = raw.validate_control_terminals(
        {"sender": 1, "lanes": [lane[:3] for lane in lanes]}, reports)
    rx_report = reports[2]
    packets = raw.rx.changes(rx_report["before"]["rx_queue_packets"],
                             rx_report["after"]["rx_queue_packets"])
    retrans = {}
    for host, report in reports.items():
        issues, _ = raw.rx.comparable(report["before"], report["after"], traffic=True)
        errors.extend(f"R{host} {msg}" for msg in issues)
        if report["before"]["pswpout"] != report["after"]["pswpout"]:
            errors.append(f"R{host} swapout")
        if report["foreign"] or report["listeners"]:
            errors.append(f"R{host} unexpected traffic or listener")
        expected = {(source, port) if host == 1 else (port, source)
                    for _, port, data, ctrl in lanes for source in (data, ctrl)}
        rows = report["terminal"]
        tuples = Counter((row["local_port"], row["peer_port"]) for row in rows)
        if tuples != Counter(expected) or any(
                not raw.diag.is_tcp_flow_socket(row) or not row["tcp_info_present"] or
                (row["local_ip"], row["peer_ip"]) != (raw.IP[host], raw.IP[3 - host])
                for row in rows):
            errors.append(f"R{host} missing or mismatched TCP_INFO terminal receipts")
        retrans[host] = {f'{row["local_port"]}:{row["peer_port"]}': row["retrans_total"]
                         for row in rows if row["retrans_total"] != 0}
    tx = reports[1]["endpoint"]
    rx = reports[2]["endpoint"]
    sums = []
    for lane, sent, received in zip(lanes, tx["lanes"], rx["lanes"], strict=True):
        queue, port, source, _ = lane
        if raw.rss.predict(inventory[2]["rss"], *raw.IP.values(), source, port)["queue"] != queue:
            errors.append(f"q{queue} RSS calculation changed")
        if (sent["bytes"] != received["bytes"] or
                received["at_drained"]["bytes_received"] != sent["bytes"] or
                sent["at_t0"]["unacked"] != 0 or sent["at_t0"]["notsent"] != 0 or
                not sent["last_write_ns"] <= sent["drained_received_ns"] <= tx["t0_ns"] <= sent["shutdown_ns"] or
                sent["pacing"] != load.PACING_RATE or
                any(v != 2 * load.WINDOW for row in (sent, received) for v in row["window"].values())):
            errors.append(f"q{queue} byte, drain, timing, pacing, or socket-window mismatch")
        if packets[f"rx{queue}_packets"] * 1500 < received["bytes"] * .85:
            errors.append(f"q{queue} missing planned ingress")
        sums.append(received["bits_per_second"] / load.NS)
    if tx["close_trigger_ns"] < tx["close_due_ns"]:
        errors.append("premature close trigger")
    if sum(sums) < case["gbps"] * (1 - raw.BASE_RATE_ERROR):
        errors.append("actual TCP receive rate below 99% of target")
    if sum(packets[f"rx{q}_packets"] for q, *_ in lanes) < .98 * sum(packets.values()):
        errors.append("unplanned queues account for more than 2% of RX packets")
    return errors, retrans, sums, packets


def inspect_fins(lanes, observations):
    fins = []
    for queue, port, _, control in lanes:
        rows = []
        for host in (1, 2):
            packets = observations[host]["headers"]
            sent = [r for r in packets if (r["sport"], r["dport"], r["flags"], r["payload"])
                    == (control, port, 0x11, 0)]
            if not sent:
                break
            first = sent[0]
            ack_seq = (first["seq"] + 1) % (1 << 32)
            matching = [r for r in sent if r["seq"] == first["seq"]]
            ack = next((r for r in packets if (r["sport"], r["dport"], r["ack"])
                        == (port, control, ack_seq) and r["flags"] & 0x10), None)
            if ack is None or ack["ns"] < first["ns"]:
                break
            rows.append({"first_seq": first["seq"], "attempts": len(matching),
                         "first_fin_to_ack_ns": ack["ns"] - first["ns"],
                         "repeat_before_ack": len(matching) == 2 and matching[1]["ns"] < ack["ns"]})
        traces = [tuple(map(int, line.split()[2:])) for line in observations[1]["trace"]
                  if line.startswith("retrans ") and int(line.split()[2]) == control]
        matching_trace = len(rows) == 2 and traces == [
            (control, port, 4, rows[0]["first_seq"], (rows[0]["first_seq"] + 1) % (1 << 32), 17, 0)]
        fins.append({"queue": queue, "control": [control, port], "pcap": rows,
                     "trace_matches_fin": matching_trace,
                     "reproduced": (matching_trace and all(r["repeat_before_ack"] for r in rows)
                                    and rows[0]["first_seq"] == rows[1]["first_seq"])})
    return fins


def run(phase, suffix, revision):
    folder = raw.ROOT / f"{EVIDENCE}-{suffix}"
    if phase != "smoke":
        smoke = json.loads((raw.ROOT / f"{EVIDENCE}-smoke-02/result.json").read_text())
        if not smoke["network_pass"] or not smoke["observation_pass"] or smoke["revision"] != revision:
            raise ValueError("same-revision smoke must pass")
    if phase == "b":
        control = json.loads((raw.ROOT / f"{EVIDENCE}-a-02/result.json").read_text())
        if not control["reproduced"] or control["revision"] != revision:
            raise ValueError("A must reproduce the FIN sequence before B")
    folder.mkdir(mode=0o700)
    inventory = {host: json.loads(raw.output(raw.remote_argv(host, "inspect"))) for host in raw.HOSTS}
    observe.store(folder / "preflight.json", inventory)
    if any(row["commit"] != revision or row["binaries"] != inventory[1]["binaries"]
           or row["iperf_sha256"] != inventory[1]["iperf_sha256"] for row in inventory.values()):
        raise ValueError("fixed two-host revision or runtime mismatch")
    for host in (1, 2):
        observe.store(folder / f"idle-r{host}.json", json.loads(raw.output(raw.remote_argv(host, "idle"))))
    historical, _ = observe.historical()
    lanes = [(*lane, 28000 + i) for i, lane in enumerate(historical)]
    case = {"local": raw.IP[1], "peer": raw.IP[2], "lanes": lanes,
            "gbps": 4 if phase == "smoke" else 46, "seconds": 2 if phase == "smoke" else 30,
            "delay_ms": 20 if phase == "b" else 0}
    observe.store(folder / "case.json", case)
    # The historical observer excludes DATA. Use its per-listener generated
    # templates with the known control ports as explicit inclusion predicates.
    control_plan = [(q, port, ctrl) for q, port, _, ctrl in lanes]
    tcp, trace = observe.filters(control_plan)
    tcp = tcp.replace("not src port", "src port").replace("not dst port", "dst port")
    trace = trace.replace(" != ", " == ")
    # Prove the exact BPF against synthetic packets of both types, on this build.
    observe.prove_filter(historical, {port: ctrl for _, port, _, ctrl in lanes}, folder)
    proof = folder / "bpf-proof-input.pcap"
    filtered = subprocess.run(["tcpdump", "-nr", str(proof), "-w", "-", tcp],
                              check=True, capture_output=True)
    headers = list(observe.read_pcap(filtered.stdout))
    expected = {(ctrl, port) for _, port, _, ctrl in lanes}
    if len(headers) != 16 or {(r["sport"], r["dport"]) for r in headers} != (
            expected | {(dst, src) for src, dst in expected}):
        raise ValueError("unexpected exact BPF capture")
    duration = 50 if phase != "smoke" else 15
    observe.store(folder / "exact-filter.json", {"tcp": tcp, "matches": sorted(expected)})
    answers = {}
    exits = {}
    with ExitStack() as stack:
        def launch(argv, name, limit):
            err = stack.enter_context((folder / f"{name}.stderr").open("xb"))
            child = stack.enter_context(subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=err, text=True))
            stack.callback(child.wait, limit)
            return child

        collectors = [launch(observe_argv(host, folder / f"r{host}-capture", tcp, trace, duration),
                             f"r{host}-observe", duration + 10) for host in (1, 2)]
        for child in collectors:
            if child.stdout.readline().strip() != "ready":
                raise RuntimeError("capture readiness failed")
        runners = {}
        for host in (2, 1):
            argv = ["timeout", "-k", "2", str(case["seconds"] + 13), "python3", "-B",
                    str(Path(__file__).resolve()), "node", str(host), str(folder), json.dumps(case)]
            if host == 2:
                argv = ["ssh", "-n", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5",
                        "r770-2", raw.shlex.join(argv)]
            runners[host] = launch(argv, f"r{host}-runner", case["seconds"] + 17)
            if runners[host].stdout.readline().strip() != "ready":
                raise RuntimeError(f"R{host} launcher did not reach readiness")
        for host, child in runners.items():
            payload, _ = child.communicate(timeout=case["seconds"] + 8)
            exits[host] = child.returncode
            if child.returncode == 0:
                answers[host] = json.loads(payload)
        capture_exits = [child.wait(duration + 10) for child in collectors]
    obs = {host: json.loads(subprocess.check_output(
        observe.on_host(host, "show", folder, f"r{host}-capture"), text=True)) for host in (1, 2)}
    errors, retrans, rates, packets = endpoints_grade(case, answers, inventory)
    diag_errors = []
    for host in (1, 2):
        issues, trace_match = observe.grade_observation(host, [lane[:3] for lane in lanes], answers, obs[host])
        diag_errors.extend(issues)
        if not trace_match:
            diag_errors.append(f"R{host} trace count differs from socket terminals")
    if any(exits.values()) or any(capture_exits):
        diag_errors.append("nonzero load or collector exit status")
    after = {host: json.loads(raw.output(raw.remote_argv(host, "inspect"))) for host in (1, 2)}
    observe.store(folder / "postflight.json", after)
    if any(after[host]["identity"] != inventory[host]["identity"] for host in (1, 2)):
        errors.append("endpoint identity changed")
    fins = inspect_fins(lanes, obs)
    exact_control_counts = {f"{ctrl}:{port}": 1 for _, port, _, ctrl in lanes}
    outcome = {
        "revision": revision, "phase": phase, "case": case, "load_exit": exits,
        "observation_errors": diag_errors, "observation_pass": not diag_errors,
        "network_errors_except_retrans": errors, "retrans": retrans,
        "network_pass": not errors and not any(retrans.values()),
        "reproduced": (not errors and not diag_errors and retrans == {1: exact_control_counts, 2: {}}
                       and all(row["reproduced"] for row in fins)),
        "received_gbps": sum(rates), "per_lane_gbps": rates, "queue_packets": packets,
        "captures": {host: obs[host]["stats"] for host in (1, 2)}, "fin": fins,
        "reports": answers, "observations": obs,
    }
    observe.store(folder / "result.json", outcome)
    print(json.dumps({key: val for key, val in outcome.items()
                      if key not in ("reports", "observations", "queue_packets")}), flush=True)
    return 0 if outcome["observation_pass"] and (phase != "smoke" or outcome["network_pass"]) else 1


if __name__ == "__main__":
    mode = sys.argv[1]
    if mode == "node":
        node(int(sys.argv[2]), Path(sys.argv[3]))
    else:
        if mode not in ("smoke", "a", "b") or not re.fullmatch(r"[a-z0-9-]+", sys.argv[2]):
            raise ValueError("expected a named experiment, smoke, a or b")
        sys.exit(run(mode, sys.argv[2], sys.argv[3]))
