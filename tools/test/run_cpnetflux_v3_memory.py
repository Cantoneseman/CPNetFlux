"""Loopback correctness, exact range tails, mode agreement and publication."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile


def exercise(binary, mode, mismatch=False, lanes=4):
    with tempfile.TemporaryDirectory(dir="/dev/shm", prefix="cpnetflux-v3-test-") as folder:
        root = Path(folder)
        tx, rx = root / "tx", root / "rx"
        tx.mkdir()
        rx.mkdir()
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        size = 161 * 2**20 + 137
        args = ["127.0.0.1", "127.0.0.1", str(port), str(lanes), str(size)]
        env = {"PATH": os.defpath, "CPNETFLUX_BENCH_INTERVALS":"1"}
        if mode in ("stripemap", "stripefolio"):
            env["CPNETFLUX_RECEIVER_PLACEMENT_PROFILE"] = "1"
        with subprocess.Popen([binary, "send", *args, mode, tx], env=env, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as server:
            try:
                assert server.stdout.readline() == "READY\n", server.stderr.read()
                client = subprocess.run([binary, "receive", *args, "mf" if mismatch else mode, rx],
                                        env=env, capture_output=True, text=True, timeout=20)
                output, error = server.communicate(timeout=20)
            finally:
                if server.poll() is None:
                    server.kill()
            if mismatch:
                assert client.returncode and server.returncode and not (rx / "sample").exists()
                return
            assert not client.returncode and not server.returncode, (client.stderr, error)
            source, target = json.loads(output), json.loads(client.stdout)
            for row in source, target:
                assert row["transport"] == "v3_tcp" and row["checksum"] == "crc32c"
                assert row["mode"] == mode and row["lanes"] == lanes and row["ranges"] == (4 if lanes == 1 else lanes * 2), (row, lanes)
                assert row["bytes"] == size == sum(c["bytes"] for c in row["connections"])
                assert row["transfer_s"] > 0 and row["gbps"] > 0
            assert source["sha256"] == target["sha256"]
            if mode in ("stripemap", "stripefolio"):
                rows = [v.split() for v in client.stderr.splitlines() if v.startswith("CPNETFLUX_PLACEMENT ")]
                assert sum(int(v[6]) for v in rows) == size
                assert abs(sum(float(v[7]) for v in rows) - target["read_cpu"]) < 1e-7
                assert "CPNETFLUX_WARM " in client.stderr
            else:
                assert "CPNETFLUX_PLACEMENT " not in client.stderr
            if mode in ("map", "fresh", "mm", "cold", "stripemap", "stripefolio"):
                assert all(target[k]>0 for k in ("header_cpu","read_cpu","crc_cpu","state_cpu"))
                if mode=="map":
                    assert target["prepare_minor"]>target["minor_faults"]
            assert (tx / "sample").exists() == (mode == "ff")
            if mode in ("mf", "ff"):
                with (rx / "sample").open("rb") as f:
                    assert hashlib.file_digest(f, "sha256").hexdigest() == source["sha256"]
            else:
                assert not any(rx.iterdir())
            return source["sha256"]


if __name__ == "__main__":
    if shutil.disk_usage("/dev/shm").free < 600 * 2**20:
        raise SystemExit(77)
    assert len({exercise(sys.argv[1], m) for m in ("mm", "cold", "map", "fresh", "stripemap", "stripefolio", "mf", "ff")}) == 1
    exercise(sys.argv[1], "mm", True)
    exercise(sys.argv[1], "mm", lanes=1)
