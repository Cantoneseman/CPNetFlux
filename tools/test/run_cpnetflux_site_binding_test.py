#!/usr/bin/env python3
"""Verify V3 site binding with real control and data TLS on loopback."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import re
import socket
import subprocess
import tempfile
import time

from cpnetflux_fault_proxy import FaultProxy
from run_gridftp_control_mtls_smoke import connect, command, free_port, make_credentials, read_line


def fingerprint(cert):
    public = subprocess.check_output(["openssl", "x509", "-in", str(cert), "-pubkey", "-noout"])
    der = subprocess.check_output(["openssl", "pkey", "-pubin", "-outform", "DER"], input=public)
    return hashlib.sha256(der).hexdigest()


def run(build, work):
    ca, server_cert, server_key, client_cert, client_key, _ = make_credentials(work)
    root = work / "export"
    root.mkdir()
    payload = bytes(range(256)) * 4096
    (root / "inbox").mkdir()
    (root / "inbox" / "data.bin").write_bytes(payload)
    archive_payload = payload[::-1]
    (root / "archive").mkdir()
    (root / "archive" / "data.bin").write_bytes(archive_payload)
    (root / "recovery").mkdir()
    recovery_files = {f"lane-{index}.bin": bytes([index]) + payload * 2 for index in range(8)}
    for name, contents in recovery_files.items():
        (root / "recovery" / name).write_bytes(contents)
    site_dir = work / "site"
    site_dir.mkdir(mode=0o700)
    (site_dir / ".lock").touch(mode=0o600)
    policy = site_dir / "v3-policy"
    pin = fingerprint(client_cert)
    revision = "1" * 32
    expiry = int(time.time()) + 180
    records = (f"peer {pin} {expiry}\n"
               f'grant {pin} {expiry} download inbox {revision} 0 "{root / "inbox"}"\n'
               f'grant {pin} {expiry} download archive {"2" * 32} 0 "{root / "archive"}"\n'
               f'grant {pin} {expiry} download recovery {"3" * 32} 0 "{root / "recovery"}"\n')
    def set_policy(contents):
        pending = site_dir / "pending-policy"
        pending.touch(mode=0o600)
        pending.write_text("CPNETFLUX_SITE_POLICY 1\n" + contents)
        pending.replace(policy)
    set_policy(records)
    port = free_port()
    with (work / "server.log").open("w") as log:
        with subprocess.Popen([
            str(build / "cpnetflux-gridftp-server"), "--host", "127.0.0.1", "--port", str(port),
            "--root", str(root), "--tls-mode", "required", "--tls-cert-file", str(server_cert),
            "--tls-key-file", str(server_key), "--tls-ca-file", str(ca),
            "--tls-client-auth", "required", "--data-tls-mode", "required",
            "--site-policy", str(policy), "--site-max-lanes", "4",
        ], stdout=log, stderr=subprocess.STDOUT) as server:
            try:
                for _ in range(100):
                    assert server.poll() is None, (work / "server.log").read_text()
                    try:
                        with connect(port, ca, client_cert, client_key) as control:
                            assert read_line(control).startswith("220 ")
                        break
                    except (ConnectionRefusedError, TimeoutError):
                        time.sleep(0.02)
                else:
                    raise AssertionError("managed server did not listen")

                def start():
                    control = connect(port, ca, client_cert, client_key)
                    try:
                        assert read_line(control).startswith("220 ")
                        assert command(control, "USER cpnetflux") == 331
                        assert command(control, "PASS cpnetflux") == 230
                        assert command(control, "XDIR GET inbox") == 504
                        assert command(control, "XCPNETFLUX V3 CHECKSUM=crc32c DATA_TLS=required") == 504
                        assert command(control, "XCPNETFLUX V3 CHECKSUM=crc32c "
                                       "DATA_TLS=required SITE_BIND=1") == 200
                        assert command(control, "STOR unrelated") == 502
                        assert command(control, "SIZE inbox/data.bin") == 213
                        assert command(control, "SIZE inbox/../data.bin") == 550
                        control.sendall(b"EPSV\r\n")
                        reply = read_line(control)
                        match = re.fullmatch(r"229 .*\(\|\|\|([0-9]+)\|\) site_bind=([a-f0-9]{64})", reply)
                        assert match, "missing one-time data proof"
                        return control, int(match[1]), match[2].encode()
                    except BaseException:
                        control.close()
                        raise

                a, a_port, a_proof = start()
                b, b_port, b_proof = start()
                with a, b:
                    assert a_proof != b_proof
                    with connect(a_port, ca, client_cert, client_key) as data:
                        data.sendall(b_proof)
                        assert data.recv(1) == b""
                    assert read_line(a).startswith("425 ")
                    with connect(b_port, ca, client_cert, client_key) as data:
                        data.sendall(b_proof)
                        b.sendall(b"XDIR GET inbox\r\n")
                        reply = read_line(b)
                        assert reply.startswith("150 "), reply

                c, c_port, c_proof = start()
                with c, connect(c_port, ca, client_cert, client_key) as data:
                    data.sendall(c_proof)
                    assert command(c, "XDIR PUT inbox") == 550

                server_pin = fingerprint(server_cert)

                def download(alias, expected, host="127.0.0.1", extra=()):
                    dest = work / f"received-{alias}"
                    receipt = work / f"{alias}.summary.json"
                    result = subprocess.run([
                        str(build / "cpnetflux-tree-download-client"), "--host", host,
                        "--local-bind-address", "127.0.0.1", "--port", str(port), "--source-dir", alias,
                        "--dest-dir", str(dest), "--tls-mode", "required", "--tls-ca-file", str(ca),
                        "--tls-server-name", "localhost", "--tls-peer-spki-sha256", server_pin,
                        "--tls-cert-file", str(client_cert), "--tls-key-file", str(client_key),
                        "--data-tls-mode", "required", "--site-managed", "on",
                        "--site-data-port-base", "20200", "--summary-json", str(receipt),
                        "--transfer-timeout-ms", "9000", *extra,
                    ], capture_output=True, text=True, timeout=14)
                    if result.returncode != 0:
                        diagnostic = receipt.read_text()[-3500:] if receipt.exists() else ""
                        raise AssertionError(result.stderr + result.stdout + diagnostic)
                    summary = json.loads(receipt.read_text())
                    assert summary["result"] == "pass", summary
                    assert summary["control_tls_verified"] and summary["data_tls_verified"], summary
                    assert summary["completed_files"] == len(expected), summary
                    assert sorted(path.name for path in dest.iterdir() if path.is_file() and
                                  path.suffix == ".bin") == sorted(expected)
                    for name, contents in expected.items():
                        assert hashlib.sha256((dest / name).read_bytes()).digest() == hashlib.sha256(contents).digest(), name
                    return summary

                with ThreadPoolExecutor(max_workers=2) as pool:
                    transfers = [pool.submit(download, alias, {"data.bin": contents}) for alias, contents in
                                 (("inbox", payload), ("archive", archive_payload))]
                    for transfer in transfers:
                        receipt = transfer.result()
                        assert receipt["data_connect_count"] == 1, receipt
                        assert receipt["bytes_transferred"] == len(payload), receipt

                # Relay encrypted bytes unchanged and close one owned DATA flow after payload starts.
                proxy = FaultProxy("127.0.0.4", "127.0.0.1", port, 20200, count=12,
                                   drop_bytes=1536 * 1024, drops=1, delay=0.0001,
                                   log=work / "recovery-proxy.jsonl")
                try:
                    recovered = download("recovery", recovery_files, host="127.0.0.4", extra=(
                        "--connections", "4", "--file-parallelism", "4", "--control-reuse", "worker",
                        "--data-session-reuse", "tree", "--file-scheduling", "dynamic",
                        "--reconnect-attempts", "2"))
                    assert proxy.dropped == 1, recovered
                    assert recovered["lane_local_recovery_count"] == 1, recovered
                    assert recovered["data_connect_count"] == 5, recovered
                    assert recovered["recovery_attempts_used"] == 1, recovered
                finally:
                    proxy.close()

                old, old_port, consumed = start()
                with old, connect(old_port, ca, client_cert, client_key) as data:
                    data.sendall(consumed)
                    assert command(old, "XDIR PUT inbox") == 550
                replay, replay_port, new_proof = start()
                with replay, connect(replay_port, ca, client_cert, client_key) as data:
                    assert new_proof != consumed
                    data.sendall(consumed)
                    assert data.recv(1) == b""
                    assert read_line(replay).startswith("425 ")
                set_policy(records + f'grant {pin} {expiry} upload inbox {revision} 0 "{root / "inbox"}"\n')
                active, active_port, active_proof = start()
                with active, connect(active_port, ca, client_cert, client_key) as data:
                    data.sendall(active_proof)
                    assert command(active, "XDIR PUT inbox") == 150
                    set_policy("")
                    assert data.recv(1) == b""
                    assert read_line(active).startswith("550 ")
                with connect(port, ca, client_cert, client_key) as control:
                    assert read_line(control).startswith("530 ")
            finally:
                if server.poll() is None:
                    server.terminate()
                    server.wait(timeout=5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, required=True)
    opts = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="cpnetflux-site-binding-") as temp:
        run(opts.build_dir.resolve(), Path(temp))
