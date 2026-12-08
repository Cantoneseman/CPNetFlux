#!/usr/bin/env python3
"""Run the bounded R770 5 GiB headroom diagnosis at a fixed build."""

import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import time

INITIAL_RUN = "2026-12-07-r770-large-file-headroom-01"
DIAGNOSIS_RUN = "2026-12-07-r770-large-file-headroom-02"
COMPARISON_RUN = "2026-12-07-r770-large-file-headroom-ab"
RUN = os.environ.get("CPNETFLUX_HEADROOM_RUN", DIAGNOSIS_RUN)
COLD_THP_RUNS = tuple("2026-12-07-r770-cold-thp-admission-01" + suffix
                      for suffix in ("", "-tls", "-ab", "-long", "-retry", "-resume", "-tls-resume", "-short", "-short-tls", "-short-egress", "-egress", "-tls-pages", "-tls-profile", "-tls-profile-retry"))
TAIL_RUNS = tuple(COLD_THP_RUNS[0] + "-tail-" + phase
                  for phase in ("admission", "matrix", "steady", "tls", "admission-retry", "steady-profile", "tls-smoothing", "steady-recheck", "range-diag", "target-vma-diag", "checkpoint-encoding"))
CHECKPOINT_REVERSE_RUNS = tuple(COLD_THP_RUNS[0] + "-tail-checkpoint-reverse" + suffix
                                for suffix in ("", "-retry"))
CHECKPOINT_RECOVERY = COLD_THP_RUNS[0] + "-tail-checkpoint-recovery"
if RUN not in (*COLD_THP_RUNS, *TAIL_RUNS, *CHECKPOINT_REVERSE_RUNS, CHECKPOINT_RECOVERY, INITIAL_RUN, DIAGNOSIS_RUN, COMPARISON_RUN, "2026-12-07-r770-large-file-headroom-mtls",
               "2026-12-07-r770-large-file-headroom-mtls-02", "2026-12-07-r770-forward-path-02",
               "2026-12-07-r770-forward-path-affinity", "2026-12-07-r770-forward-path-admission",
               "2026-12-07-r770-rx-irq-overlap-01", "2026-12-07-r770-rx-irq-overlap-01-receipt",
               "2026-12-07-r770-rx-page-profile-01", "2026-12-07-r770-rx-page-profile-01-retry"):
    # The annual node applies its own fixed run ID allowlist before any I/O.
    if not RUN.startswith("2026-12-08-r770-45g-pacing-clock"):
        raise ValueError("unexpected headroom run ID")
os.environ["CPNETFLUX_ANNUAL_RUN"] = RUN

import r770_annual_optimized_runner as annual
import r770_annual_optimized_node as node
import r770_tcp_diag as diag
import run_r770_receive_cost as rx

sys.path.insert(0, str(Path(__file__).with_name("diagnostics") /
                       "cpnetflux_rss_queue_control_66"))
import rss

ARMS = ("baseline", "cold", "resident", "raw", "shared")
ORIGINAL_ENV = node.env
ORIGINAL_ARGS = node.cp_client_args
DATA_PORT = 45596


def argv(host, *args):
    command = ["env", "CPNETFLUX_HEADROOM_RUN=" + RUN, "python3", "-B", str(Path(__file__).resolve()), "node", *map(str, args)]
    if host == 1:
        return command
    return ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "r770-2",
            shlex.join(command)]


annual.argv = argv


def profile_env(mode, role=None):
    env = ORIGINAL_ENV(mode, role)
    arm = os.environ.get("CPNETFLUX_HEADROOM_ARM", "baseline")
    profile = arm in ("cold", "resident")
    env.update(CPNETFLUX_EXPERIMENTAL_SENDER_PACING_SCOPE=(
                   "task" if arm == "shared" and role == "sender" else "lane"),
               CPNETFLUX_EXPERIMENTAL_DIRECT_MMAP_RECEIVE="off",
               CPNETFLUX_RECEIVER_PROFILE="1" if profile else "0",
               CPNETFLUX_RECEIVER_CPU_PROFILE="1" if profile else "0",
               CPNETFLUX_SENDER_CPU_PROFILE="1" if profile else "0",
               CPNETFLUX_RANGE_TIMING="on" if profile else "off",
               CPNETFLUX_MAPPED_WRITE_PROFILE="1" if profile else "0",
               CPNETFLUX_DIAGNOSTIC_RESIDENT_TARGET="on" if arm == "resident" and role == "receiver" else "off")
    return env


def client_args(mode, label, peer):
    args, env = ORIGINAL_ARGS(mode, label, peer)
    if os.environ.get("CPNETFLUX_HEADROOM_ARM") in ("cold", "resident"):
        args[args.index("--phase-timing") + 1] = "on"
    return args, env


node.env = profile_env
node.cp_client_args = client_args


def raw_service_args(_mode, _label):
    return (["iperf3", "-s", "-B", node.IP, "-p", str(DATA_PORT), "-1", "-J", "-i", "0.1"],
            os.environ.copy(), DATA_PORT)


def raw_client(label, host):
    args = ["iperf3", "-c", f"192.168.100.{host}", "-B", node.IP, "-p", str(DATA_PORT),
            "-R", "-P", "4", "-b", "12G", "--pacing-timer", "175", "-l", "256K",
            "-w", "1M", "-n", str(node.SIZE if RUN == DIAGNOSIS_RUN else node.SIZE // 4), "-i", "0.1", "-J", "--get-server-output"]
    proc, result = node.run_client(args, os.environ.copy())
    (node.OUT / (label + ".client.log")).write_text(proc.stdout + "\n" + proc.stderr)
    result["summary"] = json.loads(proc.stdout or "{}")
    return result


def node_main(action, args):
    arm = args[1].split("-")[-1] if action in ("cp-client", "service", "sha") else "baseline"
    if arm in ARMS:
        os.environ["CPNETFLUX_HEADROOM_ARM"] = arm
    if action == "service" and arm == "raw":
        node.service_args = raw_service_args
    if action == "cp-client" and arm == "raw":
        node.emit(raw_client(args[1], int(args[2])))
        return 0
    if action == "sha":
        result = node.target_sha(args[0], args[1], int(args[2]))
        info = (node.slot(args[1]) / "dataset/f000000.bin").stat()
        result.update(inode=info.st_ino, device=info.st_dev)
        node.emit(result)
        return 0
    if action in ("cp-client", "service"):
        os.umask(0o077)
    sys.argv[1:] = [action, *args]
    return node.main()


def samples_for(label, host):
    return annual.read_watch_records(node.OUT / f"{label}.r{host}.watch.jsonl")


def raw_socket_gate(records, host, label):
    # iperf3 reuses the listener port for control and DATA. Terminal byte counts
    # identify DATA; the remaining control flow is still checked for retransmits.
    terminal = {}
    for entry in records:
        row = entry.get("socket")
        if (entry["kind"] == "destroy" and diag.is_tcp_flow_socket(row)
                and max(row.get("bytes_sent") or 0, row.get("bytes_received") or 0) >= 2**20):
            terminal[diag.socket_key(row)] = row
    saved = diag.is_data_socket
    try:
        diag.is_data_socket = lambda row: diag.socket_key(row) in terminal
        return annual.socket_gate(records, host, label)
    finally:
        diag.is_data_socket = saved


def queue_report(gate, config, before, after):
    packets = rx.changes(before["rx_queue_packets"], after["rx_queue_packets"])
    flows = []
    for item in gate["data_flows"]:
        terminal = item["terminal_event"] or {}
        prediction = rss.predict(config, item["peer_ip"], item["local_ip"],
                                 item["peer_port"], item["local_port"])
        queue = prediction["queue"]
        flows.append(dict(**item, rss=prediction, queue_packets_delta=packets.get(f"rx{queue}_packets"),
                          terminal_tcp_bytes=terminal.get("bytes_received")))
    return {"flows": flows, "all_queue_packets_delta": packets}


def validate_residency(label, receiver, target):
    log = node.OUT / (label + ".client.log")
    if receiver != 1:
        command = ["ssh", "-o", "BatchMode=yes", "r770-2", shlex.join(["cat", str(log)])]
        raw = subprocess.check_output(command, text=True, timeout=8)
    else:
        raw = log.read_text()
    note, = [json.loads(line.split(" ", 1)[1]) for line in raw.splitlines()
             if line.startswith("CPNETFLUX_TARGET_RESIDENCY ")]
    if (note["inode"], note["device"], note["bytes"]) != (
            target["inode"], target["device"], node.SIZE):
        raise ValueError("prepared FD differs from published file")
    if note["page_bytes"] * note["resident_pages"] != node.SIZE:
        raise ValueError("target was not fully resident")
    return note


def sample(index, arm, sender, initial, source=None, label=None, mode="mmap"):
    receiver = 3 - sender
    label = label or f"headroom-{index:02d}-{arm}"
    row = dict(arm=arm, sender=sender, receiver=receiver, decision="rejected",
               expected_bytes=node.SIZE)
    mkdir = False
    try:
        if arm != "raw":
            rx.require_capacity(annual.call(receiver, "snapshot"), node.SIZE)
            annual.call(receiver, "mkdir", label)
            mkdir = True
        row["service"] = annual.call(sender, "service", mode, label)
        row["before"] = before = annual.both("snapshot")
        row["result"] = result = annual.transfer(label, mode, sender, receiver)
        time.sleep(0.4)
        row["after"] = after = annual.both("snapshot")
        records = {host: samples_for(label, host) for host in annual.HOSTS}
        nets = {host: rx.comparable(before[host], after[host]) for host in annual.HOSTS}
        socket_gates = {}
        for host in annual.HOSTS:
            if arm == "raw":
                gate = raw_socket_gate(records[host], host, label)
            else:
                gate = annual.socket_gate(records[host], host, label, expected_data_streams=node.LANES)
            reading = [entry["resource"] for entry in records[host] if entry["kind"] == "sample"]
            if not reading:
                raise ValueError("resource samples unavailable")
            row.setdefault("resource", {})[host] = {
                "min_available_kib": min(item["available_kib"] for item in reading),
                "errors": sorted(set(reason for item in reading
                                     for reason in rx.violations(before[host], item))),
                "host_tcp_retrans_delta": after[host]["tcp_retrans"] - before[host]["tcp_retrans"],
            }
            socket_gates[host] = gate
        row.update(socket_gate=socket_gates, network=nets,
                   socket_pair_errors=annual.socket_pair_errors(socket_gates))
        config = rss.parse(initial[receiver]["nic"]["rss"])
        row["receiver_rss"] = queue_report(socket_gates[receiver], config, before[receiver], after[receiver])

        if result["returncode"] != 0:
            raise ValueError("client process exited " + str(result["returncode"]))
        if arm != "raw":
            receipt = annual.call(sender, "cp-receipt", label)
            row["sender_receipt"] = receipt
            annual.validate_cp(result, receipt, mode, sender, receiver, node.SIZE,
                               phase_diagnostic=RUN.endswith(("-tls-profile", "-tls-profile-retry")))
            target = result.get("checked_target") or annual.call(receiver, "sha", mode, label, node.SIZE)
            row["target"] = target
            if (target["bytes"], target["sha256"]) != (source["bytes"], source["sha256"]):
                raise ValueError("independent target SHA or byte count mismatch")
            if len(receipt["pacing"]) != node.LANES or any(
                    lane["rate_bytes_per_second"] != node.SENDER_PACING_RATE or lane["spacing_violations"]
                    for lane in receipt["pacing"]):
                raise ValueError("sender pacing profile mismatch")
            if RUN == COMPARISON_RUN:
                pacing = receipt["pacing"]
                want_scope = "task" if arm == "shared" else "lane"
                total_rate = 6000000000 if arm == "shared" else 0
                burst = 262212 if arm == "shared" else 0
                frame_count = node.SIZE // 262144
                if (result["summary"].get("data_frame_logical_bytes") != 262144
                        or result["summary"].get("phase_timing_schema") is not None
                        or result["summary"].get("checksum_algorithm") != "crc32c"
                        or {lane["lane"] for lane in pacing} != set(range(4))
                        or sum(lane["frames"] for lane in pacing) != frame_count
                        or sum(lane["wire_bytes"] for lane in pacing) != node.SIZE + frame_count * 68
                        or any(lane["scope"] != want_scope
                               or lane["task_rate_bytes_per_second"] != total_rate
                               or lane["burst_bytes"] != burst
                               or lane["frames"] == 0 for lane in pacing)):
                    raise ValueError("A/B pacing coverage or profile mismatch")
            if arm == "resident":
                row["prepare"] = validate_residency(label, receiver, target)
            cpu = result["controller_cpu"]
            row["receiver_cpu_s_per_gib"] = (cpu["user_s"] + cpu["system_s"]) / (node.SIZE / 2**30)
            row["diagnostic_task_gbps"] = node.SIZE * 8e-9 / result["seconds"]
        else:
            end = result["summary"]["end"]
            if len(end["streams"]) != 4 or any(x["receiver"]["bytes"] < 2**20 for x in end["streams"]):
                raise ValueError("raw TCP lacks four payload streams")
            row["raw_received"] = end["sum_received"]
            if RUN == DIAGNOSIS_RUN and row["raw_received"]["bytes"] < node.SIZE:
                raise ValueError("raw TCP completed with less than 5 GiB")
        row["completed"] = True
        errors = [reason for host in annual.HOSTS for reason in
                  [*nets[host][0], *socket_gates[host]["errors"], *row["resource"][host]["errors"]]]
        errors.extend(row["socket_pair_errors"])
        if any(after[host]["pswpout"] != before[host]["pswpout"] for host in annual.HOSTS):
            errors.append("host swapout delta")
        if errors:
            row["errors"] = errors
        else:
            row["decision"] = "accepted"
    except Exception as exc:
        row["error"] = str(exc)
    finally:
        try:
            if not annual.call(sender, "stop", label) or (mkdir and not annual.call(receiver, "remove", label)):
                raise RuntimeError("temporary target or listener remains")
            row["cleanup"] = "pass"
        except Exception as exc:
            row["cleanup"] = str(exc)
            row["decision"] = "rejected"
        annual.record(label, row)
    return {key: row[key] for key in ("arm", "sender", "decision", "completed", "diagnostic_task_gbps",
                                      "raw_received", "errors", "error", "cleanup") if key in row}


def main(commit):
    initial = annual.prepare_preflight(commit)
    prepared = []
    runs = []
    outcome = {"rows": runs}
    try:
        for host in annual.HOSTS:
            annual.call(host, "prepare")
            prepared.append(host)
        annual.record("socket-diag-loopback", annual.both("diag-selftest"))
        schedule = ((2, ("raw", "cold", "resident")),) if RUN == DIAGNOSIS_RUN else (
            (1, ("baseline",)), (2, ("baseline", "raw", "cold", "resident")))
        if RUN == COMPARISON_RUN:
            pairs = tuple(arm for pair in range(5)
                          for arm in (("baseline", "shared") if pair % 2 == 0
                                      else ("shared", "baseline")))
            schedule = ((1, pairs), (2, pairs))
        for sender, arms in schedule:
            source = annual.call(sender, "seed", node.SIZE)
            annual.record(f"source-r{sender}", source)
            if source["bytes"] != node.SIZE or source["violations"]:
                raise RuntimeError(f"R{sender} source admission failed")
            try:
                for arm in arms:
                    report = sample(len(runs) + 1, arm, sender, initial, source)
                    runs.append(report)
                    print(json.dumps(report), flush=True)
                    if report["cleanup"] != "pass":
                        raise RuntimeError("sample cleanup failed")
            finally:
                if not annual.call(sender, "remove", "source"):
                    raise RuntimeError("seed cleanup failed")
    finally:
        outcome["cleanup"] = {}
        for host in prepared:
            try:
                cleaned = annual.call(host, "clean")
                outcome["cleanup"][host] = cleaned
                outcome.setdefault("identity_unchanged", {})[host] = annual.call(host, "identity") == initial[host]
            except Exception as exc:
                outcome["cleanup"][host] = {"error": str(exc)}
        annual.record("postflight", outcome)
    if not all(all(clean.get(key) for key in ("payload_removed", "credential_removed", "listeners_empty"))
               for clean in outcome["cleanup"].values()) or not all(outcome["identity_unchanged"].values()):
        raise RuntimeError("postflight cleanup or identity failed")


if __name__ == "__main__":
    os.umask(0o077)
    if sys.argv[1] == "node":
        sys.exit(node_main(sys.argv[2], sys.argv[3:]))
    if sys.argv[1] != "run":
        raise ValueError("expected run or node")
    main(sys.argv[2])
