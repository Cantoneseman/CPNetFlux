#!/usr/bin/env python3
"""Exercise station management using two independently initialized TLS agents."""

import os
import socket
import ssl
import subprocess
import sys
import time
import unittest

from run_cpnetflux_site_test import CLI, SitePairingTest


class AgentTest(SitePairingTest):
    def setUp(self):
        super().setUp()
        self.cli("guangzhou", "import-card", str(self.export("shenzhen")),
                 "--fingerprint", self.sz["fingerprint"])
        self.cli("shenzhen", "import-card", str(self.export("guangzhou")),
                 "--fingerprint", self.gz["fingerprint"])

    def start(self, name, address):
        process = subprocess.Popen(
            [sys.executable, str(CLI), "--state-dir", str(self.root / name), "serve"],
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
        )
        self.addCleanup(self.stop, process)
        for _ in range(80):
            self.assertIsNone(process.poll())
            try:
                with socket.create_connection((address, 49191), timeout=0.1):
                    return process
            except OSError:
                time.sleep(0.025)
        self.fail("site agent did not listen")

    @staticmethod
    def stop(process):
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=4)
        process.stderr.close()

    def test_confirm_restart_and_local_authorization(self):
        root = self.root / "project-a"
        root.mkdir()
        gz_peer = self.gz["site_id"]
        sz_peer = self.sz["site_id"]
        self.assertEqual(self.cli("shenzhen", "list-peers")["peers"][0]["status"], "imported")
        self.assertEqual(self.cli("shenzhen", "list-peers")["peers"][0]["grants"], [])
        server = self.start("guangzhou", "127.0.0.3")
        self.assertEqual(self.cli("shenzhen", "confirm-peer", gz_peer)["status"], "confirmed")
        self.assertEqual(self.cli("guangzhou", "list-peers")["peers"][0]["status"], "confirmed")
        self.cli("guangzhou", "grant", sz_peer, "--direction", "upload", "--alias", "inbox",
                 "--root", str(root), "--valid-for", "3600")
        grant, = self.cli("guangzhou", "list-peers")["peers"][0]["grants"]
        self.assertEqual((grant["direction"], grant["alias"], grant["overwrite"]), ("upload", "inbox", False))
        policy = self.root / "guangzhou" / "v3-policy"
        self.assertIn(f'upload inbox {grant["revision"]} 0', policy.read_text())
        self.assertEqual(policy.stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.cli("shenzhen", "list-peers")["peers"][0]["grants"], [])
        self.stop(server)
        self.start("guangzhou", "127.0.0.3")
        self.assertEqual(self.cli("shenzhen", "confirm-peer", gz_peer)["status"], "confirmed")
        self.assertEqual(len(self.cli("guangzhou", "list-peers")["peers"][0]["grants"]), 1)
        self.cli("guangzhou", "revoke-peer", sz_peer)
        self.assertEqual(policy.read_text(), "CPNETFLUX_SITE_POLICY 1\n")
        self.cli("guangzhou", "resolve-peer", sz_peer, error="peer is revoked")
        self.cli("guangzhou", "grant", sz_peer, "--direction", "upload", "--alias", "inbox",
                 "--root", str(root), "--valid-for", "3600", error="peer is revoked")
        self.cli("shenzhen", "confirm-peer", gz_peer, error="agent TLS confirmation failed")
        peer, = self.cli("guangzhou", "list-peers")["peers"]
        self.assertEqual((peer["status"], peer["grants"]), ("revoked", []))

    def reissue_v3(self, name):
        certificate = self.root / f"{name}-renewed.crt"
        self.openssl(
            "req", "-x509", "-new", "-key", str(self.root / f"{name}-v3.key"),
            "-subj", f"/CN={name}.example.org",
            "-addext", f"subjectAltName=DNS:{name}.example.org",
            "-addext", "extendedKeyUsage=serverAuth,clientAuth",
            "-out", str(certificate), "-days", "4",
        )
        return certificate

    def test_renew_agent_address_preserves_identity_and_grants(self):
        sz, gz = self.sz["site_id"], self.gz["site_id"]
        old_agent = self.start("guangzhou", "127.0.0.3")
        self.cli("shenzhen", "confirm-peer", gz)
        self.cli("shenzhen", "grant", gz, "--direction", "download", "--alias", "results",
                 "--root", str(self.root), "--valid-for", "3600")
        original, = self.cli("shenzhen", "list-peers")["peers"]
        old_card = self.root / "guangzhou.json"

        state_path = self.root / "guangzhou" / "state.json"
        original_state = state_path.read_bytes()
        self.init_site("unrelated", "127.0.0.5")
        self.cli("guangzhou", "renew-card", "--agent-ip", "127.0.0.4",
                 "--v3-certificate", str(self.root / "unrelated-v3.crt"), error="same V3 public key")
        self.assertEqual(state_path.read_bytes(), original_state)

        self.cli("guangzhou", "renew-card", "--agent-ip", "127.0.0.4",
                 "--v3-certificate", str(self.reissue_v3("guangzhou")))
        renewed = self.root / "guangzhou-renewed.json"
        card = self.cli("guangzhou", "export-card", str(renewed))
        self.assertEqual((card["site_id"], card["fingerprint"], card["version"]),
                         (gz, self.gz["fingerprint"], 2))
        self.import_card("shenzhen", renewed, self.gz)
        self.import_card("shenzhen", old_card, self.gz, error="older version")
        self.cli("shenzhen", "resolve-peer", gz, error="peer confirmation is required")
        self.stop(old_agent)
        self.start("guangzhou", "127.0.0.4")
        self.cli("shenzhen", "confirm-peer", gz)
        current, = self.cli("shenzhen", "list-peers")["peers"]
        for field in ("node_id", "fingerprint", "v3_fingerprint", "grants"):
            self.assertEqual(current[field], original[field])
        self.assertEqual(self.cli("guangzhou", "resolve-peer", sz)["site_id"], sz)
        self.assertEqual(self.cli("shenzhen", "resolve-peer", gz)["peer_ip"], "127.0.0.3")

        self.cli("guangzhou", "renew-card", "--refresh-agent-cert")
        self.cli("guangzhou", "export-card", str(self.root / "guangzhou-v3-card.json"))
        self.import_card("shenzhen", self.root / "guangzhou-v3-card.json", self.gz)
        self.cli("shenzhen", "confirm-peer", gz)

    def test_site_transfer_workflow(self):
        build = os.environ.get("CPNETFLUX_SITE_TEST_BUILD")
        if not build:
            self.skipTest("requires built V3 binaries")
        for name in ("shenzhen", "guangzhou"):
            (self.root / f"{name}-v3.key").chmod(0o600)
        sz, gz = self.sz["site_id"], self.gz["site_id"]
        self.start("guangzhou", "127.0.0.3")
        self.cli("shenzhen", "confirm-peer", gz)
        root = self.root / "export"
        root.mkdir()
        directory = root / "project with space"
        directory.mkdir()
        self.cli("guangzhou", "grant", sz, "--direction", "upload", "--alias", "inbox",
                 "--root", str(directory), "--valid-for", "3600")
        self.cli("guangzhou", "grant", sz, "--direction", "download", "--alias", "results",
                 "--root", str(directory), "--valid-for", "3600")
        for name, peer_name, identity in (
                ("shenzhen", "guangzhou", self.sz), ("guangzhou", "shenzhen", self.gz)):
            certificate = self.reissue_v3(name)
            self.cli(name, "renew-card", "--v3-certificate", str(certificate))
            card = self.root / f"{name}-renewed.json"
            self.cli(name, "export-card", str(card))
            self.import_card(peer_name, card, identity)
        self.cli("shenzhen", "confirm-peer", gz)
        profile = self.cli("shenzhen", "resolve-peer", gz)
        self.assertEqual((profile["local_bind"], profile["peer_ip"]), ("127.0.0.2", "127.0.0.3"))

        def command(name, action, *args):
            return [sys.executable, str(CLI), "--state-dir", str(self.root / name), action,
                    "--bin-dir", build, "--v3-key", str(self.root / f"{name}-v3.key"), *args]

        with (self.root / "v3.log").open("w") as log:
            server = subprocess.Popen(command("guangzhou", "start-v3", "--root", str(root)),
                                      stdout=log, stderr=subprocess.STDOUT)
            try:
                for _ in range(100):
                    self.assertIsNone(server.poll(), (self.root / "v3.log").read_text())
                    try:
                        with socket.create_connection(("127.0.0.3", 49192), timeout=0.1):
                            break
                    except OSError:
                        time.sleep(0.025)
                else:
                    self.fail("managed V3 did not listen")
                source = self.root / "source"
                source.mkdir()
                payload = bytes(range(256)) * 4096
                (source / "file").write_bytes(payload)

                def transfer(direction, alias, local, *extras):
                    proc = subprocess.run(command("shenzhen", "transfer", gz, "--direction", direction,
                                                  "--alias", alias, "--local-dir", str(local),
                                                  "--timeout-ms", "8000", *extras),
                                          capture_output=True, text=True, timeout=12)
                    return proc.returncode, proc.stdout + proc.stderr

                code, output = transfer("upload", "inbox", source)
                self.assertEqual(code, 0, output)
                self.assertEqual((directory / "file").read_bytes(), payload)
                destination = self.root / "download"
                code, output = transfer("download", "results", destination)
                self.assertEqual(code, 0, output)
                self.assertEqual((destination / "file").read_bytes(), payload)
                code, output = transfer("download", "results", destination, "--resume")
                self.assertEqual(code, 0, output)
                replacement = b"overwrite"
                (source / "file").write_bytes(replacement)
                code, output = transfer("upload", "inbox", source)
                self.assertNotEqual(code, 0, output)
                self.assertEqual((directory / "file").read_bytes(), payload)
                self.cli("guangzhou", "grant", sz, "--direction", "upload", "--alias", "inbox",
                         "--root", str(directory), "--valid-for", "3600", "--overwrite")
                code, output = transfer("upload", "inbox", source)
                self.assertEqual(code, 0, output + (self.root / "v3.log").read_text()[-6000:])
                self.assertEqual((directory / "file").read_bytes(), replacement)
                self.cli("guangzhou", "revoke-peer", sz)
                code, output = transfer("download", "results", self.root / "revoked")
                self.assertNotEqual(code, 0, output)
            finally:
                if server.poll() is None:
                    server.terminate()
                    server.wait(timeout=5)

    def test_unimported_certificate_cannot_confirm(self):
        self.start("guangzhou", "127.0.0.3")
        stranger = self.init_site("stranger", "127.0.0.4")
        self.import_card("stranger", self.root / "guangzhou.json", self.gz)
        self.cli("stranger", "confirm-peer", self.gz["site_id"], error="agent TLS confirmation failed")
        self.assertEqual(self.cli("guangzhou", "list-peers")["peers"][0]["status"], "imported")


if __name__ == "__main__":
    names = [name for name in unittest.defaultTestLoader.getTestCaseNames(AgentTest)
             if name in AgentTest.__dict__]
    result = unittest.TextTestRunner().run(unittest.TestSuite(AgentTest(name) for name in names))
    sys.exit(not result.wasSuccessful())
