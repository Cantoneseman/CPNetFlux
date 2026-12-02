#!/usr/bin/env python3
"""Check that a trusted TLS endpoint must also match the paired V3 public key."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

from run_gridftp_control_mtls_smoke import free_port
from run_gridftp_data_tls_smoke import generate_cert
from run_cpnetflux_tls_comfort_smoke import wait_server
from tree_smoke_common import stop_server


def run(build, work):
    cert, key = work / "server.crt", work / "server.key"
    assert generate_cert(cert, key)
    public = subprocess.check_output(["openssl", "x509", "-in", str(cert), "-pubkey", "-noout"])
    der = subprocess.check_output(["openssl", "pkey", "-pubin", "-outform", "DER"], input=public)
    pin = hashlib.sha256(der).hexdigest()
    port = free_port()
    source = work / "source"
    source.mkdir()
    payload = bytes(range(256)) * 4096
    (source / "test.bin").write_bytes(payload)
    log = work / "server.log"
    with log.open("w") as output:
        server = subprocess.Popen(
            [str(build / "cpnetflux-gridftp-server"), "--host", "127.0.0.1", "--port", str(port),
             "--root", str(work), "--tls-mode", "required", "--tls-cert-file", str(cert),
             "--tls-key-file", str(key), "--data-tls-mode", "required"],
            stdout=output, stderr=subprocess.STDOUT,
        )
    try:
        wait_server(port, cert, True)
        for name, expected in (("wrong", "0" * 64), ("good", pin)):
            destination = work / name
            cmd = [
                str(build / "cpnetflux-tree-download-client"), "--host", "127.0.0.1",
                "--port", str(port), "--source-dir", "source", "--dest-dir", str(destination),
                "--tls-mode", "required", "--tls-ca-file", str(cert), "--tls-server-name", "localhost",
                "--tls-peer-spki-sha256", expected, "--data-tls-mode", "required",
                "--transfer-timeout-ms", "5000",
            ]
            result = subprocess.run(cmd, capture_output=True, text=True, timeout=15)
            if name == "good":
                assert result.returncode == 0, result.stderr + result.stdout
                assert (destination / "test.bin").read_bytes() == payload
            else:
                assert result.returncode != 0 and "TLS peer public key mismatch" in (
                    result.stderr + result.stdout), result.stderr + result.stdout
                assert not (destination / "test.bin").exists()
    finally:
        stop_server(server, log)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, required=True)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="cpnetflux-site-tls-") as directory:
        run(options.build_dir.resolve(), Path(directory))
