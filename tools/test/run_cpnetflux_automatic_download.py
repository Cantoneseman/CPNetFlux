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
