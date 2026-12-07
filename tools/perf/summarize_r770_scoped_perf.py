#!/usr/bin/env python3
"""Classify per-workload perf script output by sampled leaf and call-chain context."""

import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import re

HEADER = re.compile(
    r"^.+? (\d+)/(\d+)\s+\[(\d+)\]\s+(\d+\.\d+):\s+"
    r"(?:(\d+)\s+cycles:\s*$|(PERF_RECORD_SWITCH (?:IN|OUT)(?: preempt)?))"
)
FRAME = re.compile(r"^\s+[0-9a-f]+\s+(.+)\s+\(([^()]*)\)\s*$")
UNKNOWN = {"[unknown]", "unknown", "[unresolved]"}
SOFTIRQ = ("handle_softirqs", "__do_softirq", "net_rx_action", "net_tx_action")
HARDIRQ = ("asm_common_interrupt", "sysvec_apic_timer_interrupt", "asm_sysvec", "irqentry_exit")
SCHEDULE = re.compile(
    r"^(?:__schedule|finish_task_switch|__switch_to(?:_asm)?|schedule(?:_timeout|_hrtimeout_range)?"
    r"|pick_next_task(?:_fair|_idle)?)(?:[.$ ]|$)"
)
MAPPED = ("MappedFileWindow::write(", "MappedFileWindow::profiledCopy")
PAGE_FAULT = ("exc_page_fault", "do_user_addr_fault", "handle_mm_fault")
PAGE_CLEAR = ("clear_page", "kernel_init_pages", "clear_highpage")
PTE = ("finish_fault", "set_pte", "folio_add_file_rmap_ptes", "pte_alloc", "alloc_pte",
       "filemap_map_pages", "do_set_pte")
TMPFS_FIRST = ("shmem_alloc_and_add_folio", "shmem_alloc_folio", "shmem_add_to_page_cache")
SOCKET = ("tcp_recvmsg", "__x64_sys_recvfrom", "sock_recvmsg", "skb_copy_datagram_iter", "recv")
CHECKPOINT = ("sortVerifiedChunks", "ChunkChecksumRecord", "buildManifestBody",
              "RangeCheckpointQueue", "FileTransaction::commit")
MAP_LIFETIME = ("unmap_region", "unmap_page_range", "__x64_sys_munmap", "__x64_sys_mmap",
                "MappedFileWindow::close(", "MappedFileWindow::ensure")
COPY = ("memcpy", "memmove")


def has(symbols, fragments):
    return any(fragment in symbol for fragment in fragments for symbol in symbols)


def classify(frames):
    if not frames or frames[0][0] in UNKNOWN:
        return "unresolved_leaf"
    leaf, leaf_dso = frames[0]
    symbols = [symbol for symbol, _ in frames]
    if has(symbols, SOFTIRQ):
        return "softirq_in_task_context"
    if has(symbols, HARDIRQ):
        return "hardirq_in_task_context"
    if any(SCHEDULE.match(symbol) for symbol in symbols):
        return "scheduler_on_cpu"
    if has(symbols, MAPPED):
        if has(symbols, PAGE_FAULT):
            if has(symbols, TMPFS_FIRST):
                return ("mapped_tmpfs_clear" if has(symbols, PAGE_CLEAR)
                        else "mapped_tmpfs_allocation_and_insert")
            if has(symbols, PTE):
                return "mapped_fault_pte_install"
            return "mapped_fault_other_or_shared"
        if has(symbols, MAP_LIFETIME):
            return "map_and_unmap"
        if "kernel" not in leaf_dso and has([leaf], COPY):
            return "mapped_user_memcpy"
        return "mapped_other"
    if has(symbols, MAP_LIFETIME):
        return "map_and_unmap"
    if has(symbols, SOCKET):
        return "socket_receive"
    if has(symbols, CHECKPOINT):
        return "checkpoint_and_commit"
    if "crc32" in leaf.lower():
        return "crc"
    if has(symbols, PAGE_FAULT):
        return "other_page_fault"
    if has([leaf], COPY):
        return "copy_unattributed"
    return "other_resolved"


def summarize(path, comm, transfer_pid, tids, workload_dso):
    counts = defaultdict(Counter)
    cycles = defaultdict(Counter)
    leaves = defaultdict(Counter)
    cpus = defaultdict(Counter)
    stack_quality = defaultdict(Counter)
    switches = defaultdict(Counter)
    off_cpu_ns = defaultdict(Counter)
    switched_out = {}
    current = None
    frames = []
    lost_records = 0
    reported_lost_samples = 0
    excluded_launch_samples = 0

    def flush():
        if current is None:
            return
        tid, cpu, weight = current
        group = str(tid) if tid in tids else "other_workload_threads"
        category = classify(frames)
        counts[group][category] += 1
        cycles[group][category] += weight
        if frames:
            leaves[category][frames[0][0]] += 1
        cpus[group][cpu] += 1
        if not any(dso.endswith("/" + workload_dso) for _, dso in frames):
            stack_quality[group]["no_product_frame"] += 1
        if any(symbol in UNKNOWN for symbol, _ in frames):
            stack_quality[group]["unknown_frame_anywhere"] += 1
        stack_quality[group]["total"] += 1

    with path.open() as source:
        for line in source:
            if "PERF_RECORD_LOST" in line:
                lost_records += 1
                match = re.search(r"\blost\s+(\d+)", line)
                if match:
                    reported_lost_samples += int(match[1])
            if line.strip() and not line[:1].isspace():
                flush()
                current = None
                frames = []
                match = HEADER.match(line)
                if not match:
                    continue
                pid, tid, cpu = map(int, match.group(1, 2, 3))
                stamp, weight, event = match.group(4, 5, 6)
                if line.split()[0] != comm or (transfer_pid is not None and pid != transfer_pid):
                    excluded_launch_samples += bool(weight)
                    continue
                if weight:
                    current = (tid, cpu, int(weight))
                elif tid in tids:
                    sec, frac = stamp.split(".")
                    ns = int(sec) * 1_000_000_000 + int(frac.ljust(9, "0"))
                    switches[str(tid)][event.removeprefix("PERF_RECORD_SWITCH ")] += 1
                    if "OUT" in event:
                        switched_out[tid] = (ns, "preempt" if "preempt" in event else "other_out")
                    elif tid in switched_out:
                        before, kind = switched_out.pop(tid)
                        off_cpu_ns[str(tid)][kind] += ns - before
                continue
            if current is not None and (frame := FRAME.match(line)):
                frames.append(frame.group(1, 2))
    flush()
    if not counts:
        raise ValueError(f"no matching cycle samples in {path}")
    return {"event": "cycles", "lost_records": lost_records, "reported_lost_samples": reported_lost_samples,
            "excluded_launch_samples": excluded_launch_samples,
            "samples_by_thread": counts, "period_sum_by_thread": cycles, "sampled_cpus_by_thread": cpus,
            "stack_quality": stack_quality, "switch_counts": switches,
            "observed_off_cpu_ns": off_cpu_ns,
            "top_leaf_symbols": {k: v.most_common(12) for k, v in leaves.items()}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stacks", type=Path)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--summary", type=Path)
    group.add_argument("--mapped-bench", action="store_true")
    parser.add_argument("--pid", type=int)
    args = parser.parse_args()
    tids = set()
    if args.summary:
        summary = json.loads(args.summary.read_text())
        tids = {row["lane_tid"] for row in summary["file_timings"]}
        if not args.pid or len(tids) != 4 or 0 in tids:
            parser.error("V3 requires a recorded process PID and four lane TIDs")
    name = "cpnetflux-mapped-cost-bench" if args.mapped_bench else "cpnetflux-tree-download-client"
    print(json.dumps(summarize(args.stacks, name[:15], args.pid, tids, name), indent=2))


if __name__ == "__main__":
    main()
