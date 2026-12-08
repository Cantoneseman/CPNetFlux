#!/usr/bin/env python3
"""Admit a cold target mount policy with scoped, fixed-RSS R770 transfers."""

import json
import os
from pathlib import Path
import re
import secrets
import shlex
import subprocess
import sys
import tempfile
import time
from statistics import median

from r770_timed_client import collect_summary

SUPERVISOR_ENTERED_NS = time.monotonic_ns()

os.environ["CPNETFLUX_HEADROOM_RUN"] = os.environ["CPNETFLUX_COLD_THP_RUN"]
import run_r770_forward_path as forward
from generate_cpnetflux_tcp_source_plan import generate

headroom, annual, node, rx = forward.headroom, forward.annual, forward.node, forward.rx
RUN = node.RUN
FIRST_ATTEMPT, TLS, MATRIX, LONG, PRIOR_ADMISSION, ADMISSION, TLS_RESUME, SHORT, SHORT_TLS, SHORT_EGRESS, EGRESS, TLS_PAGES, TLS_PROFILE, TLS_PROFILE_RETRY = headroom.COLD_THP_RUNS
TAIL_ADMISSION, TAIL_MATRIX, TAIL_STEADY, TAIL_TLS, TAIL_RETRY, STEADY_PROFILE, TLS_SMOOTHING, STEADY_RECHECK, RANGE_DIAG, TARGET_VMA_DIAG, CHECKPOINT_ENCODING = headroom.TAIL_RUNS
CHECKPOINT_RUNS = (CHECKPOINT_ENCODING, *headroom.CHECKPOINT_REVERSE_RUNS)
CHECKPOINT_CHOICES = ("startup", "cache", "cache", "startup")
PACING_CLOCK = node.is_pacing_clock_run(RUN)
PACING_COMPARISON = PACING_CLOCK and "-ab-" in RUN
EIGHT_LANES = node.LANES == 8
WINDOW_COMPARISON = PACING_CLOCK and "-eight-850-window-" in RUN
LATE_PROFILE = PACING_CLOCK and (WINDOW_COMPARISON or "-eight-850-profile-" in RUN)
LOWER_EIGHT_CEILING = EIGHT_LANES and ("-eight-850-" in RUN or "-eight-800-" in RUN)
EIGHT_CEILING = 850_000_000 if LOWER_EIGHT_CEILING else 1_000_000_000
PACING_CHOICES = ("cache", "compensated", "compensated", "cache")
WINDOW_CHOICES = ("compensated", "widewindow", "widewindow", "compensated")
TAIL_ADMISSIONS = (TAIL_ADMISSION, TAIL_RETRY)
TAIL_CLEAR = (*TAIL_ADMISSIONS, TAIL_MATRIX, TAIL_STEADY, STEADY_PROFILE, STEADY_RECHECK, RANGE_DIAG, TARGET_VMA_DIAG, *CHECKPOINT_RUNS, headroom.CHECKPOINT_RECOVERY)
PROFILE_RUNS = (TLS_PROFILE, TLS_PROFILE_RETRY)
TLS_RUNS = (TLS, TLS_RESUME, SHORT_TLS, TLS_PAGES, TAIL_TLS, TLS_SMOOTHING, *PROFILE_RUNS)
SHORT_RUNS = (SHORT, SHORT_TLS, SHORT_EGRESS, *PROFILE_RUNS)
SHARED_MOUNT_RUNS = (TLS, TLS_RESUME)
ADMISSION_RUNS = (FIRST_ATTEMPT, PRIOR_ADMISSION, ADMISSION)
SCOPED_PORTS = {45596, *range(61350, 61350 + node.LANES)}
node.IS_COMFORT = RUN in TLS_RUNS
POLICIES = {"never": "never", "within": "within_size", "unphased": "within_size", "egress": "within_size", "startup": "within_size", "tlscontrol": "within_size", "cache": "within_size", "compensated": "within_size"}
POLICIES["widewindow"] = "within_size"
LEAN_RECEIVER_CHOICES = ("startup", "tlscontrol", "cache", "compensated", "widewindow")
QUEUES = tuple(range(2, 2 + node.LANES))
CORES = ({1: (0, 1, 10, 11, 12, 13, 14, 15),
          2: (0, 2, 20, 22, 24, 26, 28, 30)} if EIGHT_LANES else
         {1: (8, 9, 10, 11), 2: (16, 18, 20, 22)})


def argv(host, *args):
    command = ["env", f"CPNETFLUX_COLD_THP_RUN={RUN}", "python3", "-B",
               str(Path(__file__).resolve()), "node", *map(str, args)]
    if host == 1:
        return command
    return ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "r770-2", shlex.join(command)]


def idle_window():
    direct_sockets = [row for row in node.cmd(["ss", "-Htn", "state", "established"]).splitlines()
                      if "192.168.100." in row]
    snapshots = []
    for index in range(3):
        snapshots.append({"utc_ns": time.time_ns(), "counters": rx.snapshot()})
        if index < 2:
            time.sleep(1)
    return {"established": direct_sockets, "snapshots": snapshots,
            "end_established": [row for row in node.cmd(["ss", "-Htn", "state", "established"]).splitlines()
                                if "192.168.100." in row]}


def prepare_plan():
    inventory = forward.inventory()
    locations = {cpu: (numa, socket, core)
                 for cpu, numa, socket, core in (
                     map(int, row.split(",")) for row in inventory["cpu_layout"].splitlines()
                     if not row.startswith("#"))}
    cores = CORES[node.HOST]
    physical = {locations[cpu] for cpu in cores}
    if not set(cores) <= os.sched_getaffinity(0) or len(physical) != node.LANES or any(
            numa != int(inventory["nic_numa"]) for numa, _, _ in physical):
        raise RuntimeError("receiver affinity is no longer on the required distinct NIC-local cores")
    irq_bindings = {}
    for queue in QUEUES:
        suffix = f"mlx5_comp{queue}@pci:{inventory['nic_pci']}"
        irqs = [row for row in inventory["irqs"].values() if row["description"] == suffix]
        if len(irqs) != 1 or not irqs[0]["effective_cpus"].isdigit():
            raise RuntimeError(f"queue {queue} needs a single observed IRQ CPU")
        irq_cpu = int(irqs[0]["effective_cpus"])
        rps = forward.NIC.parent / "queues" / f"rx-{queue}" / "rps_cpus"
        if locations[irq_cpu] in physical or int(rps.read_text().strip().replace(",", ""), 16):
            raise RuntimeError(f"queue {queue} overlaps the application or has active RPS")
        irq_bindings[queue] = irq_cpu
    identity = rx.identity()
    text, report = generate(identity["nic"]["rss"], identity["rss_fields"], node.IP,
                            f"192.168.100.{3-node.HOST}", QUEUES, range(61350, 61358),
                            candidates=16, minimum=20000, maximum=32767)
    with (node.OUT / "receiver-source-plan.txt").open("x") as stream:
        stream.write(text)
    return {"irq_bindings": irq_bindings, "receiver_cpus": cores,
            "rss_plan": report, "irq_inventory": inventory["irqs"]}


def profile_env(env):
    env.update(CPNETFLUX_RANGE_TIMING="on", CPNETFLUX_RECEIVER_CPU_PROFILE="1",
               CPNETFLUX_RECEIVER_PROFILE="1", CPNETFLUX_MAPPED_WRITE_PROFILE="1",
               CPNETFLUX_SENDER_PROFILE="1")
    return env


def client_command(mode, label, peer):
    args, env = headroom.client_args(mode, label, peer)
    args += ["--tcp-data-source-port-plan", str(node.OUT / "receiver-source-plan.txt")]
    args = ["/usr/bin/taskset", "-c", ",".join(map(str, CORES[node.HOST])), *args]
    if RUN in (*PROFILE_RUNS, STEADY_PROFILE):
        args[args.index("--phase-timing") + 1] = "on"
        profile_env(env)
    if RUN == STEADY_PROFILE:
        env["CPNETFLUX_V3_PROTOCOL_TRACE"] = "1"
    if RUN == RANGE_DIAG:
        env["CPNETFLUX_RX_RANGE_BUCKETS"] = "1"
    elif RUN == TARGET_VMA_DIAG:
        args[args.index("--phase-timing") + 1] = "on"
        env.update(CPNETFLUX_RX_RANGE_BUCKETS="windows", CPNETFLUX_RANGE_TIMING="on",
                   CPNETFLUX_RECEIVER_CPU_PROFILE="1", CPNETFLUX_MAPPED_WRITE_PROFILE="1")
    if RUN in (*CHECKPOINT_RUNS, headroom.CHECKPOINT_RECOVERY) or PACING_CLOCK:
        args[args.index("--phase-timing") + 1] = "off"
        env["CPNETFLUX_EXPERIMENTAL_RANGE_CHECKPOINT_ENCODING_CACHE"] = (
            "1" if label.split("-")[-2] in ("cache", "compensated", "widewindow") else "0")
    if WINDOW_COMPARISON and label.split("-")[-2] == "widewindow":
        env["CPNETFLUX_TCP_RECEIVE_BUFFER_BYTES"] = "2097152-eight-lane"
    return args, env


def result_client(mode, label, peer, started=None):
    args, env = client_command(mode, label, peer)
    _, result = forward.run_observed_client(args, env, label)
    if started is not None:
        result["supervisor_entered_ns"] = SUPERVISOR_ENTERED_NS
        return collect_summary(result, label, node.OUT, int(started))
    summary = node.OUT / (label + ".summary.json")
    result["summary"] = json.loads(summary.read_text()) if summary.is_file() else {}
    return result


def validate_target(mode, label):
    result = node.target_sha("mmap", label, node.SIZE)
    target = node.slot(label) / "dataset/f000000.bin"
    result.update(inode=target.stat().st_ino, device=target.stat().st_dev)
    return result


def receiver_in_namespace(mode, label, peer, mount_options, started):
    if label.split("-")[-2] in LEAN_RECEIVER_CHOICES:
        timed = node.OUT / (label + ".timed.json")
        result = json.loads(timed.read_text())
        timed.unlink()
    else:
        result = result_client(mode, label, peer, started)
    result["mount_options"] = mount_options
    if result["returncode"] == 0:
        result["checked_target"] = validate_target(mode, label)
    return result


def receive(mode, label, peer):
    if RUN in SHARED_MOUNT_RUNS:
        return result_client(mode, label, peer)
    slot = node.slot(label)
    if not slot.is_dir() or any(slot.iterdir()) or slot.is_mount():
        raise RuntimeError("private mount requires the empty owned target slot")
    policy = POLICIES[label.split("-")[-2]]
    namespace = os.readlink("/proc/self/ns/mnt")
    script = Path(__file__).with_name("run_r770_cold_thp_receiver.sh")
    anchor_wall = time.time_ns()
    started = time.monotonic_ns()
    launch = None
    if label.split("-")[-2] in LEAN_RECEIVER_CHOICES:
        args, env = client_command(mode, label, peer)
        launch = node.OUT / (label + ".launch.json")
        with launch.open("x") as stream:
            overrides = {key: value for key, value in env.items() if key.startswith("CPNETFLUX_")}
            json.dump({"args": args, "env": overrides, "started_ns": started}, stream)
    command = ["/usr/bin/sudo", "-n", "--", "/usr/bin/unshare", "--mount",
               "--propagation", "private", "/usr/bin/bash", str(script),
               str(slot), namespace, policy, str(node.SIZE), mode, label, peer,
               RUN, str(started)]
    if RUN in PROFILE_RUNS:
        perf_data = node.OUT / (label + ".perf.data")
        command[3:3] = ["/usr/bin/perf", "record", "-e", "cycles", "-F", "797",
                        "--call-graph", "dwarf,8192", "--no-buildid-cache",
                        "-o", str(perf_data), "--"]
    try:
        proc = subprocess.run(command, capture_output=True, text=True, timeout=85)
    finally:
        if launch:
            launch.unlink(missing_ok=True)
            (node.OUT / (label + ".timed.json")).unlink(missing_ok=True)
    (node.OUT / (label + ".mount.log")).write_text(proc.stderr)
    proc.check_returncode()
    if any(slot.iterdir()) or slot.is_mount():
        raise RuntimeError("private receiver slot was not cleared")
    result = json.loads(proc.stdout)
    if RUN in CHECKPOINT_RUNS or PACING_CLOCK:
        result["checkpoint_encoding_cache_requested"] = label.split("-")[-2] in ("cache", "compensated")
    if RUN in headroom.TAIL_RUNS or PACING_CLOCK:
        marks = dict(re.findall(r"^stamp_(\w+)=([0-9.]+)$", proc.stderr, re.MULTILINE))
        result["startup_trace"] = {
            "outer_started_ns": started, "outer_wall_ns": anchor_wall,
            "shell_wall_us": {key: int(value.replace(".", "")) for key, value in marks.items()},
            "runner_loaded_or_lean_entered_ns": result["supervisor_entered_ns"],
        }
    result["mount_cleanup"] = True
    return result


def node_main(action, *args):
    if action == "idle-window":
        node.emit(idle_window())
    elif action == "rss-plan":
        node.emit(prepare_plan())
    elif action == "irq-inventory":
        node.emit(forward.inventory()["irqs"])
    elif action == "service" and (PACING_CLOCK or RUN in (
            SHORT, SHORT_EGRESS, EGRESS, TLS_SMOOTHING, *TAIL_CLEAR, *PROFILE_RUNS)):
        original = forward.profile_env

        def service_env(mode, role=None):
            env = original(mode, role)
            choice = args[1].split("-")[-2]
            env["CPNETFLUX_EXPERIMENTAL_SENDER_PHASE"] = "off" if choice == "unphased" else "staggered"
            if RUN == TLS_SMOOTHING:
                env["CPNETFLUX_TCP_KERNEL_PACING_BYTES_PER_SECOND"] = (
                    "layered-tls-2000000000" if choice == "startup" else "off")
            elif choice in ("egress", "startup", "cache", "compensated", "widewindow"):
                env["CPNETFLUX_TCP_KERNEL_PACING_BYTES_PER_SECOND"] = (
                    f"layered-{EIGHT_CEILING}" if EIGHT_LANES else "layered-2000000000")
            if PACING_CLOCK:
                env["CPNETFLUX_EXPERIMENTAL_SENDER_TIMER_COMPENSATION"] = (
                    "on" if choice in ("compensated", "widewindow")
                    and (PACING_COMPARISON or LOWER_EIGHT_CEILING) else "off")
            if LATE_PROFILE:
                env["CPNETFLUX_EXPERIMENTAL_SENDER_LATE_PROFILE"] = "1"
            if RUN == STEADY_PROFILE:
                env["CPNETFLUX_V3_PROTOCOL_TRACE"] = "1"
            return profile_env(env) if RUN in (*PROFILE_RUNS, STEADY_PROFILE) else env

        node.env = service_env
        return headroom.node_main(action, args)
    elif action == "cp-client":
        node.emit(receive(*args))
    elif action == "ns-client":
        node.emit(receiver_in_namespace(*args))
    elif action == "watch":
        return node.run_socket_watcher(args[0], forward.host_sampler(args[0]), SCOPED_PORTS)
    elif action == "sha":
        mode, label, _ = args
        if RUN in SHARED_MOUNT_RUNS:
            node.emit(validate_target(mode, label))
        else:
            raise ValueError("readback occurs inside the private mount")
    else:
        return forward.node_main(action, args)
    return 0


def tls_credentials():
    work = node.CRED
    requests = annual.both("request-cert")
    ca, key = work / "ca.pem", work / "ca.key"
    node.cmd(["openssl", "req", "-new", "-x509", "-newkey", "rsa:2048", "-noenc", "-days", "1",
              "-subj", "/CN=CPNetFlux isolated R770 TLS test", "-addext", "basicConstraints=critical,CA:TRUE",
              "-keyout", str(key), "-out", str(ca)])
    token = secrets.token_urlsafe(32)
    installed = {}
    for host, csr in requests.items():
        with tempfile.TemporaryDirectory(dir=work) as directory:
            scratch = Path(directory)
            request, cert, extensions = (scratch / name for name in ("host.csr", "host.pem", "ext"))
            request.write_text(csr)
            extensions.write_text(f"subjectAltName=IP:192.168.100.{host}\nextendedKeyUsage=serverAuth\n")
            node.cmd(["openssl", "x509", "-req", "-in", str(request), "-CA", str(ca), "-CAkey", str(key),
                      "-set_serial", str(secrets.randbits(127) + 1), "-days", "1",
                      "-extfile", str(extensions), "-out", str(cert)])
            installed[host] = annual.call(host, "install-cert", data={
                "ca.pem": ca.read_text(), "host.pem": cert.read_text(),
                "gridmap": "", "policy": "", "token": token})
    annual.record("authentication", installed)


def assert_idle():
    from concurrent.futures import ThreadPoolExecutor

    with ThreadPoolExecutor(max_workers=2) as pool:
        checks = {host: pool.submit(annual.call, host, "idle-window") for host in annual.HOSTS}
        receipt = {host: check.result() for host, check in checks.items()}
    annual.record("isolation", receipt)
    for row in receipt.values():
        snapshots = [item["counters"] for item in row["snapshots"]]
        if (row["established"] or row["end_established"]
                or any(item["counters"] != snapshots[0]["counters"] for item in snapshots[1:])):
            raise RuntimeError("other traffic or errors observed in the direct-link idle window")


def execute_sample(label, mode, sender, before, source, plan):
    size = node.SIZE
    result = headroom.sample(0, "baseline", sender, before, source, label, mode=mode)
    row_path = node.OUT / (label + ".json")
    row = json.loads(row_path.read_text())
    flows = row.get("receiver_rss", {}).get("flows", [])
    errors = []
    summary = row.get("result", {}).get("summary", {})
    endpoints = summary.get("lane_endpoints", [])
    if len(flows) != node.LANES or {flow["rss"]["queue"] for flow in flows} != set(QUEUES):
        errors.append("distinct planned RSS queues not observed for every lane")
    if len(endpoints) != node.LANES or {item["tcp_last_incoming_cpu"] for item in endpoints} != set(
            plan["irq_bindings"].values()):
        errors.append("incoming data CPUs did not match the isolated receiver plan")
    if any(item.get("foreign_direct_sockets") for host in annual.HOSTS
           if (node.OUT / f"{label}.r{host}.watch.jsonl").is_file()
           for item in headroom.samples_for(label, host)):
        errors.append("external direct-link TCP observed during sample")
    if row.get("target", {}).get("verified_chunks") != size // 2**20:
        errors.append("verified chunk total did not match payload")
    if RUN not in SHARED_MOUNT_RUNS and not row.get("result", {}).get("mount_cleanup"):
        errors.append("private mount cleanup receipt missing")
    if any(summary.get(key) != value for key, value in {
            "checksum_algorithm": "crc32c", "data_frame_logical_bytes": 262144,
            "recovery_attempts_used": 0}.items()):
        errors.append("checksum, DATA, or recovery summary mismatch")
    if PACING_CLOCK:
        pacing = row.get("sender_receipt", {}).get("pacing", [])
        excess = {}
        choice = label.split("-")[-2]
        compensated = choice in ("compensated", "widewindow") and (PACING_COMPARISON or LOWER_EIGHT_CEILING)
        if WINDOW_COMPARISON:
            endpoints = summary.get("lane_endpoints", [])
            expected_buffer = 4194304 if choice == "widewindow" else 2097152
            if (len(endpoints) != node.LANES or any(
                    endpoint.get("tcp_receive_buffer_bytes") != expected_buffer for endpoint in endpoints)):
                errors.append("unexpected effective TCP receive buffer for window experiment")
        for lane in pacing:
            arrival = lane.get("late_arrival_ns", -1)
            wake = lane.get("late_wake_ns", -1)
            span = lane["last_admission_ns"] - lane["first_admission_ns"]
            required = lane["required_spacing_ns"]
            correction = lane.get("applied_timer_compensation_ns", 0)
            if (min(arrival, wake, correction) < 0 or correction > wake
                    or span != required + arrival + wake - correction or span < required
                    or lane.get("timer_compensation_enabled", False) != compensated
                    or (correction > 0) != compensated):
                errors.append(f"lane {lane['lane']} lacks a consistent pacing clock breakdown")
            excess[lane["lane"]] = {"span_ms": span / 1e6, "late_arrival_ms": arrival / 1e6,
                                    "late_wake_ms": wake / 1e6, "compensation_ms": correction / 1e6}
            if LATE_PROFILE:
                socket_write = lane.get("late_socket_write_ns", -1)
                outside_socket = lane.get("late_outside_socket_ns", -1)
                if (not lane.get("late_profile_enabled") or min(socket_write, outside_socket) < 0
                        or socket_write + outside_socket != arrival):
                    errors.append(f"lane {lane['lane']} lacks a consistent late socket profile")
                excess[lane["lane"]].update(late_socket_write_ms=socket_write / 1e6,
                                            late_outside_socket_ms=outside_socket / 1e6)
        if (set(excess) != set(range(node.LANES)) or
                sum(lane["frames"] for lane in pacing) != size // 262144):
            errors.append("pacing clock did not cover all payload lanes")
        if EIGHT_LANES:
            kernel_pacing = row.get("sender_receipt", {}).get("kernel_pacing", [])
            if (len(kernel_pacing) != node.LANES or
                    {item["lane"] for item in kernel_pacing} != set(range(node.LANES)) or any(
                        not item["enabled"] or not item["application_pacer_enabled"] or item["tls_enabled"]
                        or item["requested_bytes_per_second"] != EIGHT_CEILING
                        or item["effective_ceiling_bytes_per_second"] != EIGHT_CEILING
                        for item in kernel_pacing)):
                errors.append("eight layered plaintext TCP ceilings did not match")
        result["sender_pacing_clock"] = excess
    if RUN == TLS_SMOOTHING:
        pacing = row.get("sender_receipt", {}).get("kernel_pacing", [])
        if label.split("-")[-2] == "startup":
            if len(pacing) != 4 or {item["lane"] for item in pacing} != set(range(4)) or any(
                    not (item["enabled"] and item["application_pacer_enabled"] and item["tls_enabled"])
                    or item["requested_bytes_per_second"] != 2_000_000_000
                    or item["effective_ceiling_bytes_per_second"] != 2_000_000_000 for item in pacing):
                errors.append("four layered TLS socket ceilings not verified")
        elif pacing:
            errors.append("unexpected kernel pacing in TLS control")
    target = 40
    if RUN in TLS_RUNS:
        target = 30
    elif RUN in (*ADMISSION_RUNS, EGRESS):
        target = 35
    elif EIGHT_LANES or (PACING_COMPARISON and compensated):
        target = 45
    result = dict(result, mode=mode, acceptance_errors=errors, target_gbps=target)
    result["network_and_correctness_pass"] = result["decision"] == "accepted" and not errors
    result["target_pass"] = (result["network_and_correctness_pass"] and
                             result["diagnostic_task_gbps"] >= result["target_gbps"])
    annual.record(label + "-acceptance", result)
    print(json.dumps(result), flush=True)
    return result


def stage_pass(run, rows):
    if run in TAIL_ADMISSIONS:
        candidates = [row for row in rows if row["choice"] == "startup"]
        controls = [row["diagnostic_task_gbps"] for row in rows
                    if row["choice"] == "egress" and row["network_and_correctness_pass"]]
        if len(rows) != 4 or len(candidates) != 2 or not all(
                row["network_and_correctness_pass"] for row in candidates):
            return False
        speed = median(row["diagnostic_task_gbps"] for row in candidates)
        return speed >= (39.5 if controls else 40) and (not controls or speed > median(controls))
    if run == TAIL_MATRIX:
        if len(rows) != 20:
            return False
        for host in annual.HOSTS:
            candidates = [row for row in rows if row["sender"] == host and row["choice"] == "startup"]
            if len(candidates) != 5 or not all(row["network_and_correctness_pass"] for row in candidates):
                return False
            if median(row["diagnostic_task_gbps"] for row in candidates) < 40:
                return False
        return True
    if run == TAIL_TLS:
        return len(rows) == 6 and all(row["target_pass"] for row in rows)
    if run == TLS_SMOOTHING:
        return len(rows) == 8 and all(
            sum(row["sender"] == sender and row["choice"] == "startup" and row["target_pass"]
                for row in rows) == 3 for sender in annual.HOSTS)
    if run == STEADY_RECHECK:
        return (len(rows) == 2 and {row["sender"] for row in rows} == set(annual.HOSTS)
                and all(row["target_pass"] for row in rows))
    if WINDOW_COMPARISON:
        return ([(row["sender"], row["choice"]) for row in rows] == [
                (sender, choice) for sender in annual.HOSTS for choice in WINDOW_CHOICES]
                and all(row["network_and_correctness_pass"] for row in rows))
    if LATE_PROFILE:
        return (len(rows) == 2 and {row["sender"] for row in rows} == set(annual.HOSTS)
                and all(row["network_and_correctness_pass"] for row in rows))
    if EIGHT_LANES and not PACING_COMPARISON:
        for sender in annual.HOSTS:
            direct = [row for row in rows if row["sender"] == sender]
            if (len(direct) != 3 or not all(row["network_and_correctness_pass"] for row in direct)
                    or median(row["diagnostic_task_gbps"] for row in direct) < 45):
                return False
        return len(rows) == 6
    if PACING_COMPARISON:
        if [(row["sender"], row["choice"]) for row in rows] != [
                (sender, choice) for sender in annual.HOSTS for choice in PACING_CHOICES
        ] or not all(row["network_and_correctness_pass"] for row in rows):
            return False
        return all(median(row["diagnostic_task_gbps"] for row in rows
                          if row["sender"] == sender and row["choice"] == "compensated") >= 45
                   for sender in annual.HOSTS)
    if node.is_pacing_clock_run(run):
        return len(rows) == 2 and all(row["network_and_correctness_pass"] for row in rows)
    if run in CHECKPOINT_RUNS:
        senders = annual.HOSTS if run == CHECKPOINT_ENCODING else (2,)
        return [(row["sender"], row["choice"]) for row in rows] == [
            (sender, choice) for sender in senders for choice in CHECKPOINT_CHOICES
        ] and all(row["network_and_correctness_pass"] and
                  (row["choice"] == "startup" or row["target_pass"]) for row in rows)
    if run in (*SHORT_RUNS, STEADY_PROFILE, RANGE_DIAG, TARGET_VMA_DIAG):
        return False
    if run == TLS_PAGES:
        return len(rows) == 8 and all(
            len(candidates) == 2 and all(row["target_pass"] for row in candidates)
            for sender in annual.HOSTS
            if (candidates := [row for row in rows if row["sender"] == sender and row["choice"] == "within"])
        ) and sum(row["choice"] == "within" for row in rows) == 4
    if run == EGRESS:
        controls = [row for row in rows if row["choice"] == "within"]
        candidates = [row for row in rows if row["choice"] == "egress"]
        return (len(controls) == len(candidates) == 2
                and all(row.get("completed") for row in controls)
                and all(row["target_pass"] for row in candidates)
                and sum(row["network_and_correctness_pass"] for row in candidates) >
                    sum(row["network_and_correctness_pass"] for row in controls)
                and median(row["diagnostic_task_gbps"] for row in candidates) >
                    median(row["diagnostic_task_gbps"] for row in controls))
    if run in ADMISSION_RUNS:
        if len(rows) != 2 or not all(row["network_and_correctness_pass"] for row in rows):
            return False
        return (rows[1]["target_pass"] and
                rows[1]["diagnostic_task_gbps"] > rows[0]["diagnostic_task_gbps"])
    if run == MATRIX:
        if len(rows) != 20 or not all(row["network_and_correctness_pass"] for row in rows):
            return False
        for sender in annual.HOSTS:
            controls = [row["diagnostic_task_gbps"] for row in rows
                        if row["sender"] == sender and row["choice"] == "never"]
            candidates = [row["diagnostic_task_gbps"] for row in rows
                          if row["sender"] == sender and row["choice"] == "within"]
            if (len(controls) != 5 or len(candidates) != 5 or median(candidates) < 40
                    or median(candidates) <= median(controls)):
                return False
        return True
    return bool(rows) and all(row["target_pass"] for row in rows)


def verify_prior_stage(run, commit):
    path = node.OUT.parent / run / "postflight.json"
    if not path.is_file():
        raise RuntimeError("prior required acceptance is incomplete: " + run)
    postflight = json.loads(path.read_text())
    if not postflight.get("stage_pass") or postflight.get("commit") != commit:
        raise RuntimeError("prior acceptance did not pass at the requested commit: " + run)


def main(commit):
    if RUN == headroom.CHECKPOINT_RECOVERY:
        raise ValueError("use the independent checkpoint interrupt/resume driver")
    if RUN in (TAIL_MATRIX, TAIL_STEADY):
        verify_prior_stage(TAIL_RETRY if RUN == TAIL_MATRIX else TAIL_MATRIX, commit)
    if RUN in (MATRIX, LONG):
        verify_prior_stage(MATRIX if RUN == LONG else ADMISSION, commit)
    annual.argv = argv
    initial = annual.prepare_preflight(commit)
    prepared, cleanup, rows = [], {}, []
    failure = None
    try:
        assert_idle()
        for host in annual.HOSTS:
            annual.call(host, "prepare")
            prepared.append(host)
        annual.record("socket-diag-loopback", annual.both("diag-selftest"))
        if RUN in TLS_RUNS:
            tls_credentials()
        directions = (1,) if RUN in (*ADMISSION_RUNS, SHORT, SHORT_EGRESS, EGRESS, *TAIL_ADMISSIONS) else (1, 2)
        if RUN in headroom.CHECKPOINT_REVERSE_RUNS:
            directions = (2,)
        for sender in directions:
            receiver = 3 - sender
            plan = annual.call(receiver, "rss-plan")
            annual.record(f"r{receiver}-rss-plan", plan)
            source = annual.call(sender, "seed", node.SIZE)
            annual.record(f"r{sender}-source", source)
            if source["bytes"] != node.SIZE or source["violations"]:
                raise RuntimeError("source and memory preflight failed")
            if RUN in ADMISSION_RUNS:
                choices = ("never", "within")
            elif RUN == SHORT:
                choices = ("never", "within", "unphased", "unphased", "within", "never")
            elif RUN in (SHORT_EGRESS, EGRESS):
                choices = ("within", "egress", "egress", "within")
            elif RUN in PROFILE_RUNS:
                choices = ("never", "within")
            elif RUN in (SHORT_TLS, TLS_PAGES):
                choices = ("never", "within", "within", "never")
            elif RUN in TAIL_ADMISSIONS:
                choices = ("egress", "startup", "startup", "egress")
            elif RUN == TAIL_MATRIX:
                choices = ("egress", "startup", "startup", "egress") * 2 + ("egress", "startup")
            elif RUN in CHECKPOINT_RUNS:
                choices = CHECKPOINT_CHOICES
            elif WINDOW_COMPARISON:
                choices = WINDOW_CHOICES
            elif LOWER_EIGHT_CEILING:
                choices = ("compensated",) * (1 if LATE_PROFILE else 3)
            elif PACING_COMPARISON:
                choices = PACING_CHOICES
            elif PACING_CLOCK:
                choices = ("cache",) * (3 if EIGHT_LANES else 1)
            elif RUN in (TAIL_STEADY, STEADY_PROFILE, STEADY_RECHECK, RANGE_DIAG, TARGET_VMA_DIAG):
                choices = ("startup",)
            elif RUN == TLS_SMOOTHING:
                choices = ("startup", "tlscontrol", "startup", "startup")
            elif RUN == TAIL_TLS:
                choices = ("startup",) * 3
            elif RUN in TLS_RUNS:
                choices = ("tls", "tls", "tls")
            elif RUN == MATRIX:
                choices = ("never", "within", "within", "never") * 2 + ("never", "within")
            else:
                choices = ("within",)
            try:
                for index, choice in enumerate(choices, 1):
                    label = f"r{sender}-{index:02d}-{choice}-baseline"
                    row = execute_sample(label, "tls" if RUN in TLS_RUNS else "mmap",
                                         sender, initial, source, plan)
                    rows.append(dict(row, choice=choice))
                    if row.get("cleanup") != "pass":
                        raise RuntimeError("owned receiver or service failed to clean up")
                    if RUN in (MATRIX, LONG) and not row["network_and_correctness_pass"]:
                        raise RuntimeError("formal strict network or correctness gate rejected")
            finally:
                if not annual.call(sender, "remove", "source"):
                    raise RuntimeError("source file was not removed")
            if annual.call(receiver, "irq-inventory") != plan["irq_inventory"]:
                raise RuntimeError("receiver IRQ affinity changed")
    except Exception as error:
        failure = str(error)
        raise
    finally:
        for host in prepared:
            try:
                cleanup[host] = annual.call(host, "clean")
                cleanup[host]["identity_unchanged"] = annual.call(host, "identity") == initial[host]
            except Exception as error:
                cleanup[host] = {"error": str(error)}
        cleanup_pass = (len(cleanup) == len(annual.HOSTS) and all(
            all(result.get(key) for key in ("payload_removed", "credential_removed",
                                           "listeners_empty", "identity_unchanged"))
            for result in cleanup.values()))
        annual.record("postflight", {"commit": commit, "rows": rows, "cleanup": cleanup,
                                     "launch_error": failure,
                                     "stage_pass": failure is None and cleanup_pass and stage_pass(RUN, rows)})
        if failure is None and not cleanup_pass:
            raise RuntimeError("cleanup or original endpoint identity gate failed")


if __name__ == "__main__":
    os.umask(0o077)
    if len(sys.argv) >= 3 and sys.argv[1] == "node":
        sys.exit(node_main(sys.argv[2], *sys.argv[3:]))
    if len(sys.argv) != 3 or sys.argv[1] != "run" or not re.fullmatch("[0-9a-f]{40}", sys.argv[2]):
        sys.exit("usage: CPNETFLUX_COLD_THP_RUN=RUN python3 run_r770_cold_thp.py run COMMIT")
    main(sys.argv[2])
