#!/usr/bin/env python3
"""Exercise station management using two independently initialized TLS agents."""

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
        self.assertEqual(self.cli("shenzhen", "list-peers")["peers"][0]["grants"], [])
        self.stop(server)
        self.start("guangzhou", "127.0.0.3")
        self.assertEqual(self.cli("shenzhen", "confirm-peer", gz_peer)["status"], "confirmed")
        self.assertEqual(len(self.cli("guangzhou", "list-peers")["peers"][0]["grants"]), 1)
        self.cli("guangzhou", "revoke-peer", sz_peer)
        self.cli("guangzhou", "grant", sz_peer, "--direction", "upload", "--alias", "inbox",
                 "--root", str(root), "--valid-for", "3600", error="peer is revoked")
        self.cli("shenzhen", "confirm-peer", gz_peer, error="agent TLS confirmation failed")
        peer, = self.cli("guangzhou", "list-peers")["peers"]
        self.assertEqual((peer["status"], peer["grants"]), ("revoked", []))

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
