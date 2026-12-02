#!/usr/bin/env python3
"""Exercise site pairing through the operator CLI with real OpenSSL keys."""

import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import time
import unittest

CLI = Path(__file__).resolve().parents[1] / "site" / "cpnetflux_site.py"


class SitePairingTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.sz = self.init_site("shenzhen", "127.0.0.2")
        self.gz = self.init_site("guangzhou", "127.0.0.3")

    def cli(self, name, *args, error=None, env=None):
        result = subprocess.run(
            [sys.executable, str(CLI), "--state-dir", str(self.root / name), *args],
            text=True, capture_output=True, timeout=8, env=env,
        )
        if error is not None:
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn(error, result.stderr)
            return
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def openssl(self, *args, input=None):
        return subprocess.run(
            ["openssl", *args], input=input, capture_output=True, check=True, timeout=8,
        ).stdout

    def init_site(self, name, address):
        certificate = self.root / f"{name}-v3.crt"
        self.openssl(
            "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
            "-noenc", "-subj", f"/CN={name}.example.org",
            "-addext", f"subjectAltName=DNS:{name}.example.org",
            "-keyout", str(certificate.with_suffix(".key")), "-out", str(certificate),
            "-days", "2",
        )
        return self.cli(
            name, "init", "--name", name, "--agent-ip", address, "--agent-port", "49191",
            "--v3-ip", address, "--v3-port", "49192", "--data-port-base", "50000",
            "--tls-name", f"{name}.example.org", "--v3-certificate", str(certificate),
        )

    def export(self, name):
        card = self.root / f"{name}.json"
        self.cli(name, "export-card", str(card))
        self.assertNotIn("PRIVATE KEY", card.read_text())
        return card

    def import_card(self, name, card, identity=None, **kwargs):
        return self.cli(
            name, "import-card", str(card), "--fingerprint",
            (identity or self.sz)["fingerprint"], **kwargs,
        )

    def changed_card(self, source, **changes):
        """Re-sign intentional version conflicts and time changes with the actual site key."""
        import base64

        envelope = json.loads(source.read_text())
        envelope["card"].update(changes)
        payload = json.dumps(
            envelope["card"], sort_keys=True, separators=(",", ":"), ensure_ascii=True,
        ).encode()
        signature = self.openssl(
            "dgst", "-sha256", "-sign", str(self.root / "shenzhen" / "agent.key"),
            input=payload,
        )
        envelope["signature"] = base64.b64encode(signature).decode()
        target = self.root / "modified.json"
        target.write_text(json.dumps(envelope))
        return target

    def test_bidirectional_import_is_idempotent_and_private(self):
        card = self.export("shenzhen")
        self.assertEqual(self.import_card("guangzhou", card)["status"], "imported")
        self.assertEqual(self.import_card("guangzhou", card)["status"], "unchanged")
        self.import_card("shenzhen", self.export("guangzhou"), self.gz)
        peer, = self.cli("guangzhou", "list-peers")["peers"]
        self.assertEqual(peer["node_id"], self.sz["node_id"])
        self.assertEqual(peer["version"], 1)
        self.assertEqual(peer["status"], "imported")
        self.assertEqual(self.cli("shenzhen", "list-peers")["peers"][0]["node_id"], self.gz["node_id"])
        state = self.root / "shenzhen"
        self.assertEqual(stat.S_IMODE(state.stat().st_mode), 0o700)
        self.assertEqual(stat.S_IMODE((state / "agent.key").stat().st_mode), 0o600)
        self.assertEqual(stat.S_IMODE((state / "state.json").stat().st_mode), 0o600)

    def test_rejects_bad_fingerprint_tampering_and_expiry(self):
        card = self.export("shenzhen")
        self.import_card("guangzhou", card, self.gz, error="fingerprint mismatch")
        envelope = json.loads(card.read_text())
        envelope["card"]["v3"]["port"] += 1
        forged = self.root / "forged.json"
        forged.write_text(json.dumps(envelope))
        self.import_card("guangzhou", forged, error="invalid card signature")
        expired = self.changed_card(card, issued_at=int(time.time()) - 200, expires_at=int(time.time()) - 100)
        self.import_card("guangzhou", expired, error="card is expired")
        self.assertEqual(self.cli("guangzhou", "list-peers")["peers"], [])

    def test_rejects_version_conflicts_rollback_and_identity_replacement(self):
        card = self.export("shenzhen")
        self.import_card("guangzhou", card)
        self.import_card("guangzhou", self.changed_card(card, name="other"), error="same version")
        self.import_card("guangzhou", self.changed_card(card, version=2))
        self.import_card("guangzhou", card, error="older version")
        replacement = self.changed_card(card, version=3, node_id="1" * 32)
        self.import_card("guangzhou", replacement, error="identity replacement")
        stranger = self.init_site("stranger", "127.0.0.4")
        stranger_card = json.loads(self.export("stranger").read_text())
        sz_card = json.loads(card.read_text())
        stranger_card["card"].update(site_id=sz_card["card"]["site_id"], node_id=self.sz["node_id"], version=4)
        import base64
        payload = json.dumps(stranger_card["card"], sort_keys=True, separators=(",", ":")).encode()
        stranger_card["signature"] = base64.b64encode(self.openssl(
            "dgst", "-sha256", "-sign", str(self.root / "stranger" / "agent.key"), input=payload,
        )).decode()
        replacement.write_text(json.dumps(stranger_card))
        self.import_card("guangzhou", replacement, stranger, error="identity replacement")

    def test_rejects_malformed_and_duplicate_fields_and_self_import(self):
        card = self.export("shenzhen")
        self.import_card("shenzhen", card, error="own identity")
        invalid = self.root / "invalid.json"
        invalid.write_text('{"card": {}, "card": {}, "signature": "aaaa"}')
        self.import_card("guangzhou", invalid, error="duplicate JSON field")
        invalid.write_bytes(b" " * 32769)
        self.import_card("guangzhou", invalid, error="input exceeds")

    def test_refuses_insecure_state_permissions_and_existing_identity(self):
        self.cli("shenzhen", "init", "--name", "again", "--agent-ip", "127.0.0.2",
                 "--agent-port", "49191", "--v3-ip", "127.0.0.2", "--v3-port", "49192",
                 "--data-port-base", "50000", "--tls-name", "shenzhen.example.org",
                 "--v3-certificate", str(self.root / "shenzhen-v3.crt"), error="already initialized")
        os.chmod(self.root / "shenzhen" / "state.json", 0o644)
        self.cli("shenzhen", "list-peers", error="private state permissions")


if __name__ == "__main__":
    unittest.main()
