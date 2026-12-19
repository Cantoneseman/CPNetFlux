"""Exercise unconfigured V3 downloads, mapping failure and safe recovery."""
import argparse
import ctypes
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from gridftp_port_window import clamp_passive_data_port_base
from tree_smoke_common import file_sha256, free_port, stop_server, wait_for_control


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--fault-library", type=Path, required=True)
    args = parser.parse_args()
    if len(os.sched_getaffinity(0)) < 4 or shutil.disk_usage("/dev/shm").free < 1200 * 2**20:
        return 77
    build = args.build_dir.resolve()
    env = {"PATH": os.defpath}
    with tempfile.TemporaryDirectory(prefix="cpnetflux-auto-", dir="/dev/shm") as directory:
        root = Path(directory)
        source = root / "server" / "src"
        source.mkdir(parents=True)
        target = root / "target"
        summary = root / "report.json"
        for name, octet in [("a", 31), ("b", 73)]:
            with (source / name).open("wb") as output:
                block = bytes([octet]) * 2**20
                for _ in range(161):
                    output.write(block)
                output.write(b"unaligned tail")
        (source / "small").write_bytes(b"v3")
        (source / "frame").write_bytes(b"f" * 262144)
        (source / "two").write_bytes(b"g" * 262145)
        (source / "empty").touch()
        port = free_port()
        with (root / "server.log").open("w") as log:
            server = subprocess.Popen([build / "cpnetflux-gridftp-server", "--root", source.parent,
                "--host", "127.0.0.1", "--port", str(port), "--access-policy", "read-only",
                "--data-port-base", str(clamp_passive_data_port_base(free_port()))],
                stdout=log, stderr=subprocess.STDOUT, env=env)
        try:
            wait_for_control(port)
            command = [build / "cpnetflux", "download", "--host", "127.0.0.1",
                       "--local-bind-address", "127.0.0.1", "--port", str(port),
                       "--source-dir", "src", "--dest-dir", target,
                       "--phase-timing", "on", "--json-summary", summary]
            faulty = env | {"LD_PRELOAD": str(args.fault_library.resolve()),
                            "CPNETFLUX_MAPPED_FAULT_ROOT": str(target) + "/",
                            "CPNETFLUX_MAPPED_FAULT": "fail"}
            failed = subprocess.run(command, env=faulty, capture_output=True, timeout=25)
            assert failed.returncode > 0 and b"injected mmap ENOMEM" in failed.stderr, failed
            assert not (target / "a").exists() and not (target / "b").exists()
            result = subprocess.run(command + ["--resume"], env=env, capture_output=True, timeout=25)
            assert result.returncode == 0, result.stderr
            report = json.loads(summary.read_text())
            assert report["automatic_tcp_download"] and report["actual_transport"] == "v3"
            assert not report["automatic_tmpfs_handoff_enabled"] and not report["handoff_readv_bytes"]
            plan = report["tcp_download_plan"]
            assert plan["selected"] == "compatible" and plan["reason"] == "resume"
            assert not plan["attempts"] and not plan["packed_ranges"]
            assert report["data_transport"] == "tcp" and report["result"] == "pass"
            times = report["file_timings"]
            for original in source.iterdir():
                assert file_sha256(original) == file_sha256(target / original.name)
                chunks = [x for x in times if x["relative_path"] == original.name]
                if original.name in ("a", "b"):
                    assert chunks and all(x["receiver_write_backend"] == "tmpfs_readv" for x in chunks)
                    assert all(x["mapped_write"]["active_mapped_bytes"] == 0 for x in chunks)
                    assert sum(x["mapped_write"]["direct_received_bytes"] for x in chunks) == original.stat().st_size
                else:
                    assert len(chunks) == 1 and chunks[0]["receiver_payload_execution"] == "queued", original
            # Fault a fresh download before the first prepared page can be consumed.
            trial = command.copy()
            dest = root / "prepare"
            trial[trial.index("--dest-dir") + 1] = dest
            adaptive = env | {"CPNETFLUX_TMPFS_PREPARE": "adaptive"}
            fault = adaptive | {"LD_PRELOAD": str(args.fault_library.resolve()),
                                "CPNETFLUX_TEST_PAGE_FAILURE": "1"}
            modes = ["2", "adaptive", "local", "local_adaptive", "inline2", "group", "first", "probe"]
            if ctypes.CDLL(str(args.fault_library.resolve())).cpnetflux_test_can_fault_pages():
                failed = subprocess.run(trial, env=fault, capture_output=True, timeout=25)
                assert failed.returncode > 0 and b"injected page ENOMEM" in failed.stderr, failed.stderr
                assert not (dest / "a").exists() and not (dest / "b").exists()
                modes.insert(0, "resume")
            for mode in modes:
                child = adaptive if mode == "resume" else env | {"CPNETFLUX_TMPFS_PREPARE": mode}
                if mode in ("group", "first"):
                    child = env | {"CPNETFLUX_RECEIVE_LOCALITY": mode}
                elif mode == "resume":
                    child = child | {"CPNETFLUX_RECEIVE_LOCALITY": "group"}
                result = subprocess.run(trial + (["--resume"] if mode == "resume" else []),
                                        env=child, capture_output=True, timeout=25)
                assert result.returncode == 0, result.stderr
                info = json.loads(summary.read_text())
                times = info["file_timings"]
                expected = mode in ("group", "first") and 1 < info["connections"] <= 8
                for lane in info["lane_endpoints"]:
                    assert lane["receive_candidates"] == (info["connections"] * 3 if expected else 0)
                for timing in times:
                    assert sum(timing[k] for k in ("direct_node0_bytes", "direct_node1_bytes",
                               "direct_node_other_bytes")) == timing["mapped_write"]["direct_received_bytes"]
                for original in source.iterdir():
                    assert file_sha256(original) == file_sha256(dest / original.name)
                    if original.name not in ("a", "b"):
                        continue
                    mapped = [x["mapped_write"] for x in times if x["relative_path"] == original.name]
                    assert mapped and all(x["active_mapped_bytes"] == 0 for x in mapped)
                    pages = [x["page_preparation"] for x in mapped]
                    if mode in ("resume", "local", "group", "first", "probe") or (mode == "local_adaptive" and
                                                         not any(x["batches"] for x in pages)):
                        assert not any(x["batches"] for x in pages), pages
                    elif not any(x["failures"] for x in pages):
                        assert sum(x["bytes"] + x["bypass_bytes"] for x in pages) == original.stat().st_size, pages
                        assert 0 < max(x["peak"] for x in pages) <= (2 if mode in ("2", "inline2") else 8)
                        if mode == "inline2":
                            assert all(x["inline_batches"] == x["batches"] > 0 for x in pages)
                        assert sum(x["guard_exits"] for x in pages) <= 1
                    else:
                        # Old kernels may reject MADV_POPULATE_WRITE on this filesystem.
                        assert all(x["failures"] == x["batches"] == 1 for x in pages), pages
                shutil.rmtree(dest)
            # Use a known single file to select automatic handoff eligibility,
            # and full 2 MiB multiples in each range for inline collapse.
            single = source.parent / "single"
            single.mkdir()
            with (single / "aligned").open("wb") as output:
                for i in range(256):
                    output.write(bytes([i]) * 2**20)
            experiment = trial.copy()
            experiment[experiment.index("--source-dir") + 1] = single.name
            fresh = {"CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME": "populate"}
            for options in (fresh,
                            fresh | {"CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO": "inline2m"},
                            fresh | {"CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO": "split2m"},
                            fresh | {"CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO": "stripe2m"},
                            fresh | {"CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO": "inline2m",
                                     "CPNETFLUX_EXPERIMENTAL_RX_TRIAL": "retry"}):
                child = env | options | {"CPNETFLUX_TMPFS_WINDOWS": "1",
                                         "CPNETFLUX_RECEIVER_CPU_PROFILE": "1"}
                result = subprocess.run(experiment, env=child, capture_output=True, timeout=25)
                assert result.returncode == 0, result.stderr
                info = json.loads(summary.read_text())
                for original in single.iterdir():
                    assert file_sha256(original) == file_sha256(dest / original.name)
                if "CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO" in options:
                    stats = [t["mapped_write"]["page_preparation"] for t in info["file_timings"]]
                    assert sum(p["collapse_attempts"] for p in stats) > 0
                    assert all(p["inline_batches"] == p["batches"] for p in stats)
                for t in info["file_timings"]:
                    assert t["relative_path"] == "aligned"
                    m = t["mapped_write"]
                    p = m["page_preparation"]
                    assert p.get("frame_attempts", 0) or p["collapsed_bytes"] == t["length"]
                    assert p["collapsed_bytes"] + p["frame_bytes"] <= t["length"]
                    assert sum(w["read_s"] for w in t["tmpfs_time"]) > 0
                    assert t["tmpfs_origin_ns"] > 0
                shutil.rmtree(dest)
            for bad in ({"CPNETFLUX_EXPERIMENTAL_RX_TRIAL": "bogus"},
                        {"CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME": "bad"},
                        fresh | {"CPNETFLUX_TMPFS_PREPARE": "adaptive"}):
                result = subprocess.run(experiment, env=env | bad, capture_output=True, timeout=25)
                assert result.returncode > 0
                assert not (dest / "a").exists()
                if dest.exists():
                    shutil.rmtree(dest)
            key = "CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE"
            invalid = subprocess.run(trial, env=env | {key: "bad"}, capture_output=True, timeout=25)
            assert invalid.returncode == 2 and key.encode() in invalid.stderr
            failed = subprocess.run(trial, env=faulty | {key: "queue", "CPNETFLUX_MAPPED_FAULT_ROOT":
                                    str(dest) + "/"}, capture_output=True, timeout=25)
            assert failed.returncode > 0 and b"injected mmap ENOMEM" in failed.stderr, failed.stderr
            assert not (dest / "a").exists() and not (dest / "b").exists()
            for mode, depth, backend in [("queue", 0, "tmpfs_readv"), ("inline", 2, "tmpfs_inline_copy"),
                                         ("queue", 2, "tmpfs_queued_copy"), ("queue", 16, "tmpfs_queued_copy"),
                                         ("pwrite", 8, "tmpfs_queued_pwrite")]:
                child = env | {key: mode, "CPNETFLUX_PAYLOAD_PIPELINE_DEPTH": str(depth or 2)}
                if depth == 16:
                    child.update(CPNETFLUX_STAGE_WRITE_CONCURRENCY="2", CPNETFLUX_STAGE_WRITE_EXECUTOR="admission")
                run = subprocess.run(trial + ([] if depth else ["--resume"]), env=child,
                                     capture_output=True, timeout=25)
                assert run.returncode == 0, run.stderr
                info = json.loads(summary.read_text())
                assert info["tmpfs_write_requested"] == (backend if depth else "off")
                expected = sum((source / name).stat().st_size for name in ("a", "b")) if depth else 0
                assert info["buffered_tmpfs_bytes"] == expected
                for original in source.iterdir():
                    assert file_sha256(original) == file_sha256(dest / original.name)
                frames = [t for t in info["file_timings"] if t["relative_path"] in ("a", "b")]
                assert frames
                queued = mode != "inline" and depth
                for t in frames:
                    assert t["receiver_write_backend"] == backend
                    assert t["receiver_payload_execution"] == ("queued" if queued else "inline")
                    assert t["payload_pipeline_depth"] == (depth if queued else 0)
                    assert t["pipeline_high_watermark_bytes"] <= t["pipeline_budget_bytes"]
                    stage = t["stage_execution"]
                    assert stage["payload_ownership_bound_bytes"] <= stage["payload_budget_bytes"] <= 64 << 20
                    assert not t["mapped_write"]["active_mapped_bytes"]
                    if depth:
                        assert not t["mapped_write"]["direct_received_bytes"]
                assert sum(t["mapped_write"]["written_bytes"] for t in frames) == (0 if mode == "pwrite" else expected)
                assert sum(t[k] for t in frames for k in ("buffered_node0_bytes", "buffered_node1_bytes",
                           "buffered_node_other_bytes")) == expected
                shutil.rmtree(dest)
            # Worker owns the socket for this range and returns errors to the lane.
            rejected = subprocess.run(trial, env=env | {key: "handoff_copy", "CPNETFLUX_TMPFS_PREPARE": "handoff_adaptive"},
                                      capture_output=True, timeout=25)
            assert rejected.returncode > 0 and b"handoff copy excludes page preparation" in rejected.stderr
            for execution in ("worker", "pool", "handoff", "handoff_copy"):
                copied = execution == "handoff_copy"
                backend = "tmpfs_handoff_copy" if copied else f"tmpfs_{execution}_readv"
                owner = "handoff" if copied else execution
                worker = env | {key: execution, "CPNETFLUX_TMPFS_WINDOWS": "1"}
                failed = subprocess.run(trial, env=faulty | worker | {"CPNETFLUX_MAPPED_FAULT_ROOT": str(dest) + "/"},
                                        capture_output=True, timeout=25)
                assert failed.returncode > 0 and b"injected mmap ENOMEM" in failed.stderr, failed.stderr
                assert not (dest / "a").exists() and not (dest / "b").exists()
                for resume in (True, False):
                    run = subprocess.run(trial + (["--resume"] if resume else []), env=worker,
                                         capture_output=True, timeout=25)
                    assert run.returncode == 0, run.stderr
                    info = json.loads(summary.read_text())
                    assert info["tmpfs_write_requested"] == ("off" if resume else backend)
                    assert not info["automatic_tmpfs_handoff_enabled"]
                    total = sum((source / name).stat().st_size for name in ("a", "b"))
                    assert info["buffered_tmpfs_bytes"] == (total if copied and not resume else 0)
                    assert info["handoff_copy_bytes"] == (total if copied and not resume else 0)
                    assert info["receive_handoff_interval_bytes"] == ((4 << 20) if not resume and owner == "handoff" else 0)
                    assert info["worker_readv_bytes"] == (total if not resume and execution == "worker" else 0)
                    assert info["pool_readv_bytes"] == (total if not resume and execution == "pool" else 0)
                    assert info["handoff_readv_bytes"] == (total if not resume and execution == "handoff" else 0)
                    tids = set()
                    for t in info["file_timings"]:
                        if resume or t["relative_path"] not in ("a", "b"):
                            assert t["receive_worker_tid"] == 0 and "tmpfs_progress" not in t
                            continue
                        assert t["receiver_payload_execution"] == owner
                        tids.add(t["receive_worker_tid"])
                        assert t["receive_pool_workers"] == info["connections"] * {"pool":1, "worker":0, "handoff":3}[owner]
                        assert t["receive_handoffs"] <= t["length"] // (4 << 20)
                        if owner != "handoff":
                            assert t["receive_handoffs"] == 0 and t["receive_preferred_node"] == -1
                        assert t["receive_pool_wait_seconds"] >= 0
                        assert t["tmpfs_tick_ms"] == 50 and not t["tmpfs_time_overflow"]
                        ticks = t["tmpfs_time"]
                        assert 0 < len(ticks) <= 128
                        assert [x["tick"] for x in ticks] == sorted(set(x["tick"] for x in ticks))
                        for k in ("node0", "node1", "other"):
                            assert sum(x[k] for x in ticks) == sum(x[k] for x in t["tmpfs_progress"])
                        assert t["receiver_write_backend"] == backend
                        assert t["receive_worker_tid"] > 0 and t["receive_worker_tid"] != t["lane_tid"]
                        assert t["receive_worker_cpu_seconds"] > 0 and t["payload_pipeline_depth"] == 0
                        m = t["mapped_write"]
                        assert m["direct_received_bytes"] == (0 if copied else t["length"])
                        assert m["written_bytes"] == (t["length"] if copied else 0)
                        assert m["map_calls"] == m["unmap_calls"] and not m["active_mapped_bytes"]
                        left, prev = t["length"], 0
                        for w in t["tmpfs_progress"]:
                            size = w["node0"] + w["node1"] + w["other"]
                            assert size == min(left, 64 << 20) and w["elapsed"] >= prev
                            left, prev = left - size, w["elapsed"]
                        assert left == 0
                    if not resume and execution == "pool":
                        assert 0 < len(tids) <= info["connections"]
                    for original in source.iterdir():
                        assert file_sha256(original) == file_sha256(dest / original.name)
                    shutil.rmtree(dest)
            # Exercise the actual filesystem hash, below the chunk-reuse threshold.
            names = {"a/x": b"nested", "a-.bin": b"prefix", "empty": b"", "space name": b"data"}
            for name, payload in names.items():
                path = source.parent / "tiny" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(payload)
            tiny = command.copy()
            tiny[tiny.index("--source-dir") + 1] = "tiny"
            hashes = []
            for mode in (None, "original"):
                dest = root / (mode or "auto")
                tiny[tiny.index("--dest-dir") + 1] = dest
                child = env if mode is None else env | {"CPNETFLUX_SUMMARY_PATH": mode}
                run = subprocess.run(tiny, env=child, capture_output=True, timeout=25)
                assert run.returncode == 0, run.stderr
                report = json.loads(summary.read_text())
                assert report["automatic_tcp_download"] and report["summary_tree_hash_source"] == "filesystem_read"
                assert report["summary_path_effective"] == (mode or "cached"), report["summary_path_effective"]
                assert all((dest / name).read_bytes() == data for name, data in names.items())
                hashes.append(report["tree_hash"])
            assert hashes[0].startswith("crc32c:") and hashes[0] == hashes[1]
        finally:
            stop_server(server, root / "server.log")
        assert "CPNETFLUX_SENDER_PACING " not in (root / "server.log").read_text()
        assert "CPNETFLUX_TCP_KERNEL_PACING " not in (root / "server.log").read_text()


if __name__ == "__main__":
    raise SystemExit(main())
