#!/usr/bin/env python3
"""Verify V3 site binding with real control and data TLS on loopback."""
import argparse
import hashlib
from pathlib import Path
import re
import socket
import subprocess
import tempfile
import time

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
    port = free_port()
    with (work / "server.log").open("w") as log:
        with subprocess.Popen([
            str(build / "cpnetflux-gridftp-server"), "--host", "127.0.0.1", "--port", str(port),
            "--root", str(root), "--tls-mode", "required", "--tls-cert-file", str(server_cert),
            "--tls-key-file", str(server_key), "--tls-ca-file", str(ca),
            "--tls-client-auth", "required", "--data-tls-mode", "required",
            "--site-peer-spki-sha256", fingerprint(client_cert),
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

                dest = work / "received"
                result = subprocess.run([
                    str(build / "cpnetflux-tree-download-client"), "--host", "127.0.0.1",
                    "--local-bind-address", "127.0.0.1", "--port", str(port), "--source-dir", "inbox",
                    "--dest-dir", str(dest), "--tls-mode", "required", "--tls-ca-file", str(ca),
                    "--tls-server-name", "localhost", "--tls-peer-spki-sha256", fingerprint(server_cert),
                    "--tls-cert-file", str(client_cert), "--tls-key-file", str(client_key),
                    "--data-tls-mode", "required", "--site-managed", "on", "--transfer-timeout-ms", "5000",
                ], capture_output=True, text=True, timeout=12)
                assert result.returncode == 0, result.stderr + result.stdout
                assert (dest / "data.bin").read_bytes() == payload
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
