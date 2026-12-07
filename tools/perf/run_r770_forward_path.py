#!/usr/bin/env python3
"""Serial raw TCP and V3 direction diagnostics on the two R770 nodes."""

import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import time

DIAG = "2026-12-07-r770-forward-path-02"
AFFINITY = "2026-12-07-r770-forward-path-affinity"
ADMISSION = "2026-12-07-r770-forward-path-admission"
IRQ_OVERLAP = "2026-12-07-r770-rx-irq-overlap-01"
IRQ_RECEIPT = "2026-12-07-r770-rx-irq-overlap-01-receipt"
PAGE_PROFILE = "2026-12-07-r770-rx-page-profile-01"
PAGE_RETRY = "2026-12-07-r770-rx-page-profile-01-retry"
PAGE_RUNS = (PAGE_PROFILE, PAGE_RETRY)
PAGE_LABEL = "r1-avoid-perf-cold"
IRQ_RUNS = (IRQ_OVERLAP, IRQ_RECEIPT, *PAGE_RUNS)
RUN = os.environ.get("CPNETFLUX_FORWARD_RUN", DIAG)
if RUN not in (DIAG, AFFINITY, ADMISSION, *IRQ_RUNS):
    raise ValueError("unknown forward-path run")
if __name__ == "__main__":
    os.environ["CPNETFLUX_HEADROOM_RUN"] = RUN

import run_r770_large_file_headroom as headroom

annual, node, rx = headroom.annual, headroom.node, headroom.rx
NIC = Path("/sys/class/net") / rx.IFACE / "device"
CPU = Path("/sys/devices/system/cpu")
PROC = Path("/proc")
HZ = os.sysconf("SC_CLK_TCK")
IRQ_QUEUES = (2, 3, 4, 5)
IRQ_CPUS = (4, 6, 8, 10)
AVOID_CPUS = (16, 18, 20, 22)
IRQ_CAUSAL_CASES = (
    ("r1-overlap-a-cold", "r1-avoid-a-cold"),
    ("r1-avoid-b-cold", "r1-overlap-b-cold"),
    ("r1-avoid-baseline", "r1-overlap-baseline"),
)


def argv(host, *args):
    command = ["env", f"CPNETFLUX_FORWARD_RUN={RUN}", "python3", "-B",
               str(Path(__file__).resolve()), "node", *map(str, args)]
    if host == 1:
        return command
    return ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "r770-2",
            shlex.join(command)]


def text(path, default=None):
    try:
        return path.read_text().strip()
    except FileNotFoundError:
        if default is None:
            raise
        return default


def nic_irqs():
    return {p.name for p in (NIC / "msi_irqs").iterdir()}


def inventory():
    irqs = nic_irqs()
    pci = NIC.resolve().name
    affinity = {}
    for line in text(PROC / "interrupts").splitlines()[1:]:
        irq, _, body = line.partition(":")
        irq = irq.strip()
        if irq in irqs:
            affinity[irq] = {"description": body.split()[-1],
                             "effective_cpus": text(PROC / "irq" / irq / "effective_affinity_list", "")}
    return {
        "lscpu": subprocess.check_output(["lscpu", "-J"], text=True, env={**os.environ, "LC_ALL": "C"}),
        "cpu_layout": subprocess.check_output(["lscpu", "-p=CPU,NODE,SOCKET,CORE"], text=True),
        "nic_pci": pci, "nic_numa": text(NIC / "numa_node"),
        "nic_local_cpus": text(NIC / "local_cpulist"), "irqs": affinity,
        "governors": {p.parent.parent.name: text(p, "")
                      for p in CPU.glob("cpu[0-9]*/cpufreq/scaling_governor")},
        "clock_ticks_per_second": HZ,
        "iperf3": subprocess.check_output(["iperf3", "--version"], text=True),
    }


def irq_plan():
    if RUN not in IRQ_RUNS or node.HOST != 2:
        raise ValueError("source plan belongs to the R2 overlap receiver")
    from generate_cpnetflux_tcp_source_plan import generate

    start = time.monotonic()
    topology = inventory()
    rows = [tuple(map(int, row.split(",")))
            for row in topology["cpu_layout"].splitlines() if not row.startswith("#")]
    locations = {cpu: (numa, package, core) for cpu, numa, package, core in rows}
    irq_cores = [locations[cpu] for cpu in IRQ_CPUS]
    avoid_cores = [locations[cpu] for cpu in AVOID_CPUS]
    if (len(set(irq_cores + avoid_cores)) != 8
            or any(numa != int(topology["nic_numa"]) for numa, _, _ in irq_cores + avoid_cores)
            or not set(IRQ_CPUS + AVOID_CPUS) <= os.sched_getaffinity(0)):
        raise RuntimeError("affinity sets do not have eight distinct allowed NIC-local cores")
    bindings = []
    for queue, cpu in zip(IRQ_QUEUES, IRQ_CPUS):
        name = f"mlx5_comp{queue}@pci:{topology['nic_pci']}"
        matches = [(irq, row) for irq, row in topology["irqs"].items() if row["description"] == name]
        if len(matches) != 1 or matches[0][1]["effective_cpus"] != str(cpu):
            raise RuntimeError(f"RX queue {queue} is no longer bound to expected CPU {cpu}")
        rps = text(NIC.parent / "queues" / f"rx-{queue}" / "rps_cpus")
        if int(rps.replace(",", ""), 16):
            raise RuntimeError(f"RX queue {queue} has active RPS")
        bindings.append(dict(queue=queue, irq=matches[0][0], cpu=cpu,
                             sibling_cpus=[n for n, loc in locations.items() if loc == locations[cpu]],
                             rps_mask=rps))
    identity = rx.identity()
    raw, fields = identity["nic"]["rss"], identity["rss_fields"]
    plan, report = generate(raw, fields, node.IP, "192.168.100.1", IRQ_QUEUES,
                            range(61350, 61358), candidates=8, minimum=20000, maximum=32767)
    plan_path = node.OUT / "receiver-source-plan.txt"
    with plan_path.open("x") as file:
        file.write(plan)
    return dict(plan=report, irq_bindings=bindings,
                cpu_sets={"overlap": IRQ_CPUS, "avoid": AVOID_CPUS}, setup_seconds=time.monotonic() - start)


def owned_threads(receipt):
    processes = []
    try:
        owned = json.loads(receipt.read_text())
    except FileNotFoundError:
        return processes
    parent = PROC / str(owned["pid"])
    try:
        if rx.baseline.proc_info(owned["pid"])["start_ticks"] != owned["start"]:
            return processes
        members = {parent}
        for tid in (parent / "task").iterdir():
            children = text(tid / "children", "").split()
            members.update(PROC / child for child in children)
        for process in sorted(members):
            tasks = process / "task"
            if not tasks.exists():
                continue
            proc = {"pid": int(process.name), "threads": []}
            for thread in tasks.iterdir():
                try:
                    fields = text(thread / "stat").rsplit(")", 1)[1].split()
                    sched = text(thread / "schedstat").split()
                    proc["threads"].append({
                        "tid": int(thread.name), "state": fields[0], "cpu": int(fields[36]),
                        "user_ticks": int(fields[11]), "system_ticks": int(fields[12]),
                        "minor_faults": int(fields[7]), "major_faults": int(fields[9]),
                        "run_ns": int(sched[0]), "runqueue_ns": int(sched[1]),
                        "wait_channel": text(thread / "wchan", ""),
                    })
                except (FileNotFoundError, ProcessLookupError):
                    continue
            try:
                proc.update(rx.baseline.proc_info(int(process.name)))
            except (FileNotFoundError, ProcessLookupError):
                continue
            processes.append(proc)
    except (FileNotFoundError, ProcessLookupError):
        pass
    return processes


def host_sampler(label):
    irqs = nic_irqs()
    cpu_freq = sorted(CPU.glob("cpu[0-9]*/cpufreq/scaling_cur_freq"))
    server = node.OUT / (label + ".service.json")
    client = node.OUT / (label + ".client-pid.json")

    def sample():
        interrupts = text(PROC / "interrupts").splitlines()
        cpu_columns = interrupts[0].split()
        rows = {}
        for line in interrupts[1:]:
            irq, _, body = line.partition(":")
            if irq.strip() in irqs:
                rows[irq.strip()] = [int(v) for v in body.split()[:len(cpu_columns)]]
        net_rx = next(row.split()[1:] for row in text(PROC / "softirqs").splitlines()
                      if row.strip().startswith("NET_RX:"))
        cpu_ticks = {row.split()[0]: list(map(int, row.split()[1:]))
                     for row in text(PROC / "stat").splitlines() if re.match(r"^cpu\d+ ", row)}
        return {"host_cpu": {
            "monotonic_ns": time.monotonic_ns(),
            "columns": cpu_columns, "nic_irq": rows, "net_rx": list(map(int, net_rx)),
            "cpu_ticks": cpu_ticks,
            "scaling_freq_khz": {path.parent.parent.name: int(value)
                                 for path in cpu_freq if (value := text(path, ""))},
            "owned_processes": owned_threads(server) + owned_threads(client),
        }}
    return sample


def run_observed_client(args, env, label):
    # The timeout parent lets the sampler use the same owned-PID logic as the server.
    import resource
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    start = time.monotonic()
    with subprocess.Popen(["timeout", "--kill-after=4", "55s", *args], env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as process:
        identity = rx.baseline.proc_info(process.pid)
        (node.OUT / (label + ".client-pid.json")).write_text(json.dumps(
            {"pid": process.pid, "start": identity["start_ticks"]}))
        stdout, stderr = process.communicate()
        code = process.returncode
    seconds = time.monotonic() - start
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    (node.OUT / (label + ".client.log")).write_text(stdout + "\n" + stderr)
    return stdout, {"seconds": seconds, "returncode": code, "command": args,
                    "controller_cpu": rx.cpu_usage(before, after)}


def perf_client(args, env, label):
    # Limit perf to this workload tree. The time command and transfer run as Su.
    receipt = node.OUT / (label + ".client-pid.json")
    timing = node.OUT / (label + ".perf-client-time.txt")
    data = node.OUT / (label + ".perf.data")
    variables = [f"{key}={value}" for key, value in env.items() if key.startswith("CPNETFLUX_")]
    child = """
import json, os, pathlib, sys
receipt = pathlib.Path(sys.argv[1])
fields = pathlib.Path("/proc/self/stat").read_text().rsplit(")", 1)[1].split()
temporary = receipt.with_suffix(".tmp")
temporary.write_text(json.dumps(dict(pid=os.getpid(), start=int(fields[19]), uid=os.getuid())))
temporary.replace(receipt)
os.execv(sys.argv[2], sys.argv[2:])
"""
    command = ["/usr/bin/sudo", "-n", "/usr/bin/perf", "record", "-e", "cycles", "-F", "997",
               "--call-graph", "dwarf,8192", "--sample-cpu", "-k", "MONOTONIC",
               "--switch-events", "--no-buildid-cache", "-o", str(data), "--",
               "/usr/bin/setpriv", "--reuid", str(os.getuid()), "--regid", str(os.getgid()),
               "--init-groups", "--no-new-privs", "--",
               "/usr/bin/env", "LC_ALL=C", *variables,
               "/usr/bin/timeout", "--kill-after=4", "55s",
               "/usr/bin/time", "-o", str(timing), "-f", "%e %U %S %M %R %F",
               "/usr/bin/python3", "-I", "-c", child, str(receipt), *args]
    start = time.monotonic()
    proc = subprocess.run(command, capture_output=True, text=True)
    wrapper_seconds = time.monotonic() - start
    (node.OUT / (label + ".client.log")).write_text(proc.stdout + "\n" + proc.stderr)
    identity = json.loads(receipt.read_text()) if receipt.exists() else {}
    if proc.returncode != 0 or identity.get("uid") != os.getuid() or not data.is_file():
        raise RuntimeError(f"scoped perf client failed: exit {proc.returncode}, see {label}.client.log")
    elapsed, user, system, peak, minor, major = timing.read_text().split()
    usage = dict(user_s=float(user), system_s=float(system), peak_rss_kib=int(peak),
                 minor_faults=int(minor), major_faults=int(major))
    return dict(seconds=float(elapsed), perf_wrapper_seconds=wrapper_seconds, returncode=proc.returncode,
                command=args, perf_command=command, profile_pid=identity["pid"], profile_uid=identity["uid"],
                controller_cpu=usage)


def raw_client(label, peer):
    seconds = {"short": 1, "long": 8}[label.split("-")[-2]]
    args = ["iperf3", "-c", f"192.168.100.{peer}", "-B", node.IP, "-p", str(headroom.DATA_PORT),
            "-R", "-P", "4", "-b", "12G", "--pacing-timer", "175", "-l", "256K",
            "-w", "1M", "-t", str(seconds), "-i", "0.1", "-J", "--get-server-output"]
    stdout, row = run_observed_client(args, os.environ.copy(), label)
    row["summary"] = json.loads(stdout or "{}")
    return row


def profile_env(mode, role=None):
    env = headroom.profile_env(mode, role)
    if os.environ.get("CPNETFLUX_HEADROOM_ARM") == "cold":
        env["CPNETFLUX_SENDER_PROFILE"] = "1"
    return env


def client(label, peer):
    args, env = headroom.client_args("mmap", label, peer)
    if label in ("r1-pinned-cold", "r1-pinned-baseline"):
        if node.HOST != 2 or RUN not in (AFFINITY, ADMISSION):
            raise ValueError("unexpected receiver affinity sample")
        args = ["taskset", "-c", "4,6,8,12,14,16,20,24", *args]
    if RUN in IRQ_RUNS:
        if node.HOST != 2 or (label != PAGE_LABEL and not any(label in pair for pair in IRQ_CAUSAL_CASES)):
            raise ValueError("unexpected RX IRQ overlap sample")
        args += ["--tcp-data-source-port-plan", str(node.OUT / "receiver-source-plan.txt")]
        cpus = IRQ_CPUS if label.startswith("r1-overlap-") else AVOID_CPUS
        args = ["/usr/bin/taskset", "-c", ",".join(map(str, cpus)), *args]
    if RUN in PAGE_RUNS:
        row = perf_client(args, env, label)
    else:
        _, row = run_observed_client(args, env, label)
    summary = node.OUT / (label + ".summary.json")
    row["summary"] = json.loads(summary.read_text()) if summary.exists() else {}
    return row


def sender_receipt(label):
    receipt = node.cp_receipt(label)
    lines = (node.OUT / (label + ".service.log")).read_text().splitlines()
    receipt["phase_records"] = [json.loads(line.split(" ", 1)[1]) for line in lines
                                if line.startswith("CPNETFLUX_PERSISTENT_TIMING ")]
    return receipt


def node_main(action, args):
    if action == "inventory":
        node.emit(inventory())
        return 0
    if action == "irq-plan":
        node.emit(irq_plan())
        return 0
    if action == "watch":
        return node.run_socket_watcher(args[0], host_sampler(args[0]))
    if action == "cp-receipt":
        node.emit(sender_receipt(args[0]))
        return 0
    node.env = profile_env
    if action == "cp-client":
        mode, label, peer = args
        arm = label.split("-")[-1]
        os.environ["CPNETFLUX_HEADROOM_ARM"] = arm
        node.emit(raw_client(label, peer) if arm == "raw" else client(label, peer))
        return 0
    return headroom.node_main(action, args)


def main(commit):
    annual.argv = argv
    initial = annual.prepare_preflight(commit)
    inventories = annual.both("inventory")
    annual.record("host-inventory", inventories)
    prepared, cleanup, samples = [], {}, {}
    try:
        for host in annual.HOSTS:
            annual.call(host, "prepare")
            prepared.append(host)
        annual.record("socket-diag-loopback", annual.both("diag-selftest"))
        if RUN == DIAG:
            for sender in (1, 2):
                for window in ("short", "long"):
                    label = f"r{sender}-{window}-raw"
                    samples[label] = headroom.sample(0, "raw", sender, initial, label=label)
                    print(label, json.dumps(samples[label]), flush=True)
            cases = ((1, ("r1-v3-cold",)), (2, ("r2-v3-cold",)))
        elif RUN in IRQ_RUNS:
            annual.record("receiver-source-plan", annual.call(2, "irq-plan"))
            pairs = {IRQ_OVERLAP: IRQ_CAUSAL_CASES, IRQ_RECEIPT: IRQ_CAUSAL_CASES[:1],
                     PAGE_PROFILE: ((PAGE_LABEL,),), PAGE_RETRY: ((PAGE_LABEL,),)}[RUN]
            cases = ((1, tuple(label for pair in pairs for label in pair)),)
        elif RUN == AFFINITY:
            cases = ((1, ("r1-unpinned-cold", "r1-pinned-cold")),)
        else:
            cases = ((1, ("r1-unpinned-baseline", "r1-pinned-baseline")),)
        for sender, labels in cases:
            source = annual.call(sender, "seed", node.SIZE)
            annual.record(f"source-r{sender}", source)
            if source["bytes"] != node.SIZE or source["violations"]:
                raise RuntimeError(f"R{sender} source admission failed")
            try:
                for label in labels:
                    arm = label.split("-")[-1]
                    samples[label] = headroom.sample(0, arm, sender, initial, source, label)
                    print(label, json.dumps(samples[label]), flush=True)
                    if samples[label]["cleanup"] != "pass":
                        raise RuntimeError("sample cleanup failed")
            finally:
                if not annual.call(sender, "remove", "source"):
                    raise RuntimeError("seed cleanup failed")
    finally:
        for host in prepared:
            try:
                cleanup[host] = annual.call(host, "clean")
                cleanup[host]["identity_unchanged"] = annual.call(host, "identity") == initial[host]
            except Exception as exc:
                cleanup[host] = {"error": str(exc)}
        annual.record("postflight", {"rows": samples, "cleanup": cleanup})
        if RUN in IRQ_RUNS:
            after = annual.call(2, "inventory")
            annual.record("receiver-inventory-after", after)
            if after["irqs"] != inventories[2]["irqs"]:
                raise RuntimeError("receiver IRQ affinity changed during the run")
    required = ("payload_removed", "credential_removed", "listeners_empty", "identity_unchanged")
    if set(cleanup) != {1, 2} or any(not all(x.get(k) for k in required) for x in cleanup.values()):
        raise RuntimeError("postflight failed")


if __name__ == "__main__":
    os.umask(0o077)
    if len(sys.argv) >= 3 and sys.argv[1] == "node":
        sys.exit(node_main(sys.argv[2], sys.argv[3:]))
    if len(sys.argv) != 3 or sys.argv[1] != "run":
        sys.exit("expected run <commit> or node <action>")
    main(sys.argv[2])
