"""Exercise unconfigured V3 downloads, mapping failure and safe recovery."""
import argparse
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
                    expected = "queued" if original.name == "two" else "inline"
                    assert len(chunks) == 1 and chunks[0]["receiver_payload_execution"] == expected, original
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
