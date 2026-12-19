import importlib.util
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from jsonschema import Draft7Validator

D = Path(__file__).resolve().parents[1]
AGENT = Path(os.environ.get("CPNETFLUX_AGENT", D / "agent/cpnetflux_agent.py"))
SCHEMA = json.loads((D / "schemas/desktop-agent.schema.json").read_text())
VALIDATOR = Draft7Validator(SCHEMA)
FIXTURES = json.loads((D / "tests/fixtures.json").read_text())
CREATE = next(x["message"]["params"] for x in FIXTURES["valid"] if x["name"] == "transfer.create")

class Peer:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(3)
        deadline=time.monotonic()+3
        while True:
            try:
                self.sock.connect(str(path));break
            except (FileNotFoundError,ConnectionRefusedError):
                if time.monotonic()>=deadline:
                    self.sock.close();raise
                time.sleep(.01)
        self.file = self.sock.makefile("rb")
        self.count = 0
        self.events = []
    def read(self):
        result = json.loads(self.file.readline())
        VALIDATOR.validate(result)
        return result
    def call(self, method, params):
        self.count += 1
        rid = str(self.count)
        self.sock.sendall((json.dumps({"jsonrpc":"2.0", "id":rid, "method":method, "params":params}) + "\n").encode())
        while True:
            msg = self.read()
            if msg.get("id") == rid:
                return msg
            if msg.get("method") == "transfer.event": self.events.append(msg)
    def close(self):
        self.file.close()
        self.sock.close()

class AgentTests(unittest.TestCase):
    def setUp(self):
        self.assertTrue(AGENT.exists(), "DESKTOP-SHELL-01 agent not implemented")
        self.tmp = tempfile.TemporaryDirectory()
        self.runtime = Path(self.tmp.name) / "runtime"
        self.state = Path(self.tmp.name) / "state"
        self.path = self.runtime / "agent.sock"
        self.launch()
        self.p = Peer(self.path)
    def launch(self):
        self.proc = subprocess.Popen([sys.executable, str(AGENT), "--demo", "--runtime-dir", str(self.runtime), "--state-dir", str(self.state), "--tick-ms", "30"], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        end = time.monotonic() + 5
        while not self.path.exists() and time.monotonic() < end and self.proc.poll() is None:
            time.sleep(.02)
        self.assertTrue(self.path.exists(), "agent socket missing")
    def tearDown(self):
        if hasattr(self, "p"): self.p.close()
        if hasattr(self, "proc"):
            self.proc.terminate()
            self.proc.communicate(timeout=5)
        if hasattr(self, "tmp"): self.tmp.cleanup()
    def create(self, fail=False):
        p = json.loads(json.dumps(CREATE)); p["operation_id"] = "create-" + str(time.monotonic_ns())
        if fail: p["destination"]["path"] = "demo-fail"
        return self.p.call("transfer.create", p)["result"]["snapshot"]
    def mutate(self, method, t, **extra):
        return self.p.call(method, {"transfer_id":t["transfer_id"], "operation_id":str(time.monotonic_ns()), "expected_revision":t["revision"]} | extra)
    def get(self, t): return self.p.call("transfer.get", {"transfer_id":t["transfer_id"]})["result"]["snapshot"]
    def test_v3_api_contract_preview_and_binding_clear_over_socket(self):
        contract=self.p.call('agent.getContract',{})['result']
        self.assertEqual(contract['runtime_protocol'],'v3')
        params=json.loads(json.dumps(CREATE));params.pop('operation_id')
        preview=self.p.call('transfer.validate',params)['result']
        self.assertTrue(preview['valid'])
        self.assertEqual(self.p.call('transfer.list',dict(cursor=None,limit=10))['result']['snapshots'],[])
        inv=self.p.call('node.network.inventory',dict(node_id='local'))['result']
        plan=self.p.call('node.network.plan',dict(node_id='local',inventory_revision=inv['inventory_revision'],
            requested_links=1,peer_addresses=[],selections=[dict(interface_id='demo:eth0',local_address='192.0.2.10')]))['result']
        self.p.call('node.network.apply',dict(operation_id='apply-new',node_id='local',plan_id=plan['plan_id'],inventory_revision=inv['inventory_revision'],confirm=True))
        current=self.p.call('node.network.get',dict(node_id='local'))['result']
        self.assertEqual(current['binding']['plan_id'],plan['plan_id'])
        cleared=self.p.call('node.network.clear',dict(operation_id='clear-new',node_id='local',expected_plan_id=plan['plan_id'],confirm=True))['result']
        self.assertIsNone(cleared['binding'])

    def test_transfer_list_cursor_preserves_snapshot(self):
        first=self.create();second=self.create()
        page=self.p.call('transfer.list',dict(cursor=None,limit=1))['result']
        self.assertEqual(len(page['snapshots']),1)
        self.assertIsNotNone(page['next_cursor'])
        third=self.create()
        tail=self.p.call('transfer.list',dict(cursor=page['next_cursor'],limit=1))['result']
        self.assertIsNone(tail['next_cursor'])
        ids={page['snapshots'][0]['transfer_id'],tail['snapshots'][0]['transfer_id']}
        self.assertEqual(ids,{first['transfer_id'],second['transfer_id']})
        self.assertNotIn(third['transfer_id'],ids)
    def terminal(self, t):
        end = time.monotonic() + 5
        while time.monotonic() < end:
            s = self.get(t)
            if s["state"] in ["completed", "failed", "cancelled", "recoverable"]: return s
            time.sleep(.02)
        self.fail("demo did not reach terminal state")
    def test_schema_permissions_and_bad_frames(self):
        self.assertEqual(self.path.stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.runtime.stat().st_mode & 0o777, 0o700)
        self.assertEqual(self.p.call("unknown.method", {})["error"]["code"], -32601)
        self.p.sock.sendall(b"{oops}\n")
        self.assertEqual(self.p.read()["error"]["code"], -32700)
        self.p.sock.sendall(b"x" * (1024*1024+1))
        self.assertEqual(self.p.read()["error"]["code"], -32600)
    def test_demo_survives_client_exit_and_completes(self):
        t = self.create()
        self.assertEqual(t["adapter"], "demo")
        self.assertIsNone(t["metrics"]["eta_seconds"])
        self.mutate("transfer.start", t)
        self.p.close(); self.p = Peer(self.path)
        t = self.terminal(t)
        self.assertEqual(t["state"], "completed")
        self.assertTrue(t["commit_confirmed"])
        self.assertEqual(t["metrics"]["bytes_total"], t["metrics"]["bytes_committed"])
    def test_failure_resume_and_unsupported_pause(self):
        t = self.create(True)
        self.assertEqual(self.mutate("transfer.pause", t)["error"]["data"]["code"], "unsupported")
        self.assertEqual(self.get(t)["revision"], t["revision"])
        self.assertEqual(self.mutate("transfer.resume", t, checkpoint_id="bad")["error"]["data"]["code"], "checkpoint_missing")
        self.mutate("transfer.start", t)
        t = self.terminal(t)
        self.assertEqual(t["state"], "failed")
        self.assertEqual(t["recovery"]["eligibility"], "eligible")
        old = t["attempt"]["attempt_id"]
        resumed = self.mutate("transfer.resume", t, checkpoint_id=t["recovery"]["checkpoint_id"])["result"]["snapshot"]
        self.assertNotEqual(resumed["attempt"]["attempt_id"], old)
        self.assertEqual(self.terminal(resumed)["state"], "completed")
        attempts=self.p.call("attempt.list",{"transfer_id":t["transfer_id"],"cursor":None,"limit":20})["result"]
        self.assertEqual(len(attempts["items"]),2)
        self.assertEqual({a["attempt_number"] for a in attempts["items"]},{1,2})
    def test_cancel_is_real_for_demo_and_terminal_is_preserved(self):
        t = self.create(); t = self.mutate("transfer.start", t)["result"]["snapshot"]
        t = self.mutate("transfer.cancel", t)["result"]["snapshot"]
        self.assertEqual(self.terminal(t)["state"], "cancelled")
        done = self.create(); self.mutate("transfer.start", done); done = self.terminal(done)
        reply = self.mutate("transfer.cancel", done)["result"]
        self.assertEqual(reply["outcome"], "already_terminal")
        self.assertEqual(reply["snapshot"]["state"], "completed")
    def test_subscription_replay_epoch_and_persistence(self):
        t = self.create()
        sub = self.p.call("transfer.subscribe", {"transfer_ids":[], "agent_epoch":None, "after_sequence":None})["result"]
        self.mutate("transfer.start", t)
        event = (self.p.events[0] if self.p.events else self.p.read())["params"]
        self.assertGreater(event["sequence"], sub["sequence"])
        self.p.close(); self.p = Peer(self.path)
        replay = self.p.call("transfer.subscribe", {"transfer_ids":[], "agent_epoch":sub["agent_epoch"], "after_sequence":sub["sequence"]})["result"]
        self.assertFalse(replay["reset"])
        replayed = self.p.read()["params"]
        self.assertEqual(replayed["sequence"], event["sequence"])
        self.p.close(); self.proc.terminate(); self.proc.communicate(timeout=5)
        self.launch(); self.p = Peer(self.path)
        reset = self.p.call("transfer.subscribe", {"transfer_ids":[], "agent_epoch":sub["agent_epoch"], "after_sequence":event["sequence"]})["result"]
        self.assertTrue(reset["reset"])
        self.assertNotEqual(reset["agent_epoch"], sub["agent_epoch"])
        self.assertEqual(len(reset["snapshots"]), 1)
        self.assertNotEqual(reset["snapshots"][0]["state"], "completed")
        attempts=self.p.call("attempt.list",{"transfer_id":t["transfer_id"],"cursor":None,"limit":20})["result"]["items"]
        self.assertEqual(len(attempts),1)
        self.assertEqual(attempts[0]["state"],"recoverable")
        self.assertEqual(attempts[0]["quiescence"],"confirmed")
    def test_api_v3_handshake_and_snapshot_pagination(self):
        info=self.p.call("agent.getInfo",{})["result"]
        self.assertEqual(info["api_version"],"3.0.0")
        self.assertEqual(info["max_frame_bytes"],1024*1024)
        t=self.create()
        self.assertEqual(t["effective_policy"]["resolution"],"pending")
        first=self.p.call("file.list",{"transfer_id":t["transfer_id"],"attempt_id":t["attempt"]["attempt_id"],"cursor":None,"limit":2})["result"]
        self.assertEqual(len(first["items"]),2)
        self.assertIsNotNone(first["next_cursor"])
        second=self.p.call("file.list",{"transfer_id":t["transfer_id"],"attempt_id":t["attempt"]["attempt_id"],"cursor":first["next_cursor"],"limit":2})["result"]
        self.assertEqual(second["snapshot_id"],first["snapshot_id"])
        self.assertEqual(second["snapshot_sequence"],first["snapshot_sequence"])
        self.assertNotEqual(first["items"][0]["file_id"],second["items"][0]["file_id"])
        mismatch=self.p.call("file.list",{"transfer_id":t["transfer_id"],"attempt_id":t["attempt"]["attempt_id"],"cursor":first["next_cursor"],"limit":1})
        self.assertEqual(mismatch["error"]["data"]["code"],"cursor_expired")
        ranges=self.p.call("range.list",{"transfer_id":t["transfer_id"],"attempt_id":t["attempt"]["attempt_id"],"file_id":first["items"][0]["file_id"],"generation":1,"cursor":None,"limit":20})["result"]
        self.assertEqual(ranges["kind"],"range_list")
        caps=self.p.call("node.capabilities",{"node_id":"demo"})["result"]
        self.assertEqual(caps["modes"],[])
        self.assertEqual(caps["mode_capabilities"],[])
        attempts=self.p.call("attempt.list",{"transfer_id":t["transfer_id"],"cursor":None,"limit":20})["result"]
        self.assertIsNone(attempts["attempt_id"])
        self.assertEqual(attempts["items"][0]["attempt_id"],t["attempt"]["attempt_id"])
    def test_network_binding_requires_revision_and_confirmation(self):
        info = self.p.call("agent.getInfo", {})["result"]
        self.assertIn("network_inventory", info["features"])
        inventory = self.p.call("node.network.inventory", {"node_id": "local"})["result"]
        self.assertEqual(inventory["kind"], "network_inventory")
        plan = self.p.call("node.network.plan", {
            "node_id": "local",
            "inventory_revision": inventory["inventory_revision"],
            "requested_links": 1,
            "peer_addresses": [None],
        })["result"]
        self.assertEqual(plan["kind"], "network_plan")
        self.assertFalse(plan["requires_privilege"])
        rejected = self.p.call("node.network.apply", {
            "operation_id": "network-no-confirm",
            "node_id": "local",
            "plan_id": plan["plan_id"],
            "inventory_revision": inventory["inventory_revision"],
            "confirm": False,
        })
        self.assertEqual(rejected["error"]["data"]["code"], "protocol_error")
        stale = self.p.call("node.network.apply", {
            "operation_id": "network-stale",
            "node_id": "local",
            "plan_id": plan["plan_id"],
            "inventory_revision": "stale",
            "confirm": True,
        })
        self.assertEqual(stale["error"]["data"]["code"], "revision_conflict")
        if plan["bindings"]:
            applied = self.p.call("node.network.apply", {
                "operation_id": "network-apply",
                "node_id": "local",
                "plan_id": plan["plan_id"],
                "inventory_revision": inventory["inventory_revision"],
                "confirm": True,
            })["result"]
            self.assertEqual(applied["outcome"], "applied")
            verified = self.p.call("node.network.verify", {
                "node_id": "local", "plan_id": plan["plan_id"]
            })["result"]
            self.assertTrue(verified["verified"])
            self.assertFalse(verified["physical_path_verified"])

    def test_real_command_uses_persisted_network_binding(self):
        self._assert_real_command_uses_persisted_network_binding()

    def test_network_binding_rejects_incomplete_plan(self):
        inventory = self.p.call("node.network.inventory", {"node_id": "local"})["result"]
        plan = self.p.call("node.network.plan", {
            "node_id": "local", "inventory_revision": inventory["inventory_revision"],
            "requested_links": 2, "peer_addresses": [],
        })["result"]
        self.assertEqual(len(plan["bindings"]), 1)
        reply = self.p.call("node.network.apply", {
            "operation_id": "incomplete", "node_id": "local",
            "plan_id": plan["plan_id"], "inventory_revision": inventory["inventory_revision"],
            "confirm": True,
        })
        self.assertEqual(reply["error"]["data"]["code"], "invalid_state")

    def test_network_plan_does_not_pretend_to_apply_peer_mapping(self):
        inventory = self.p.call("node.network.inventory", {"node_id": "local"})["result"]
        plan = self.p.call("node.network.plan", {
            "node_id": "local", "inventory_revision": inventory["inventory_revision"],
            "requested_links": 1, "peer_addresses": ["198.51.100.2"],
        })["result"]
        self.assertEqual(plan["bindings"][0]["peer_address"], "198.51.100.2")
        self.p.call("node.network.apply", {
            "operation_id": "mapped-peer", "node_id": "local",
            "plan_id": plan["plan_id"], "inventory_revision": inventory["inventory_revision"],
            "confirm": True,
        })

    def test_network_binding_survives_agent_restart(self):
        inventory = self.p.call("node.network.inventory", {"node_id": "local"})["result"]
        plan = self.p.call("node.network.plan", {
            "node_id": "local", "inventory_revision": inventory["inventory_revision"],
            "requested_links": 1, "peer_addresses": [],
        })["result"]
        params = {"operation_id": "persistent-bind", "node_id": "local",
                  "plan_id": plan["plan_id"], "inventory_revision": inventory["inventory_revision"],
                  "confirm": True}
        applied = self.p.call("node.network.apply", params)
        self.p.close(); self.proc.terminate(); self.proc.communicate(timeout=5)
        self.launch(); self.p = Peer(self.path)
        self.assertEqual(self.p.call("node.network.apply", params)["result"], applied["result"])
        self.assertTrue(self.p.call("node.network.verify", {
            "node_id": "local", "plan_id": plan["plan_id"],
        })["result"]["verified"])

    def test_network_plan_excludes_link_local_and_matches_peer_family(self):
        import types
        spec = importlib.util.spec_from_file_location("cpnetflux_agent_plan", AGENT)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        agent = object.__new__(module.Agent)
        agent.store = {"profiles": {"remote": {"host": "198.51.100.2"}}, "network_plans": {}}
        agent.save = lambda: None
        agent._network_inventory = lambda node: {
            "inventory_revision": "revision", "warnings": [], "interfaces": [
                {"interface_id": "linux:eth0", "kind": "virtual", "state": "up",
                 "carrier": True, "addresses": ["fe80::1", "192.0.2.10"]},
                {"interface_id": "linux:eth1", "kind": "physical", "state": "up",
                 "carrier": True, "addresses": ["fe80::2"]},
            ],
        }
        plan = agent._network_plan("remote", "revision", 2, [])
        self.assertEqual(len(plan["bindings"]), 1)
        self.assertEqual(plan["bindings"][0]["local_address"], "192.0.2.10")

    def _assert_real_command_uses_persisted_network_binding(self):
        import types
        spec = importlib.util.spec_from_file_location("cpnetflux_agent_binding", AGENT)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            source.mkdir()
            bindir = root / "bin"
            bindir.mkdir()
            executable = bindir / "cpnetflux-tree-upload-client"
            executable.write_text("#!/bin/sh\nexit 0\n")
            executable.chmod(0o700)
            ca = root / "ca.pem"
            ca.write_text("test CA")
            token = root / "token"
            token.write_text("test-token")
            token.chmod(0o600)
            agent = object.__new__(module.Agent)
            agent.args = types.SimpleNamespace(demo=False)
            agent.core_bin_dir = bindir
            agent.store = {
                "profiles": {"n1": {
                    "node_id": "n1", "host": "198.51.100.2", "control_port": 22310,
                    "auth_mode": "token", "ca_path": str(ca), "server_name": "node.example",
                    "credential_ref": "file:" + str(token),
                }},
                "network_bindings": {"n1": {
                    "local_bind_addresses": ["192.0.2.10", "192.0.2.11"],
                }},
            }
            task = {
                "policy": module.Agent.policy_defaults(),
                "direction": "upload",
                "source": {"path": str(source)},
                "destination": {"node_id": "n1", "path": "dataset"},
                "attempt": {"attempt_number": 1},
                "backend_evidence": {"event_log": str(root / "events"),
                                     "summary": str(root / "summary")},
            }
            command = agent.build_real_command(task)
            self.assertIn("--link-set-links", command)
            self.assertEqual(command[command.index("--link-set-links") + 1], "2")
            self.assertIn("--local-bind-addresses", command)
            self.assertEqual(command[command.index("--local-bind-addresses") + 1],
                             "192.0.2.10,192.0.2.11")

            self.assertNotIn("--tcp-download-policy", command)
            downloader = bindir / "cpnetflux-tree-download-client"
            downloader.write_text("#!/bin/sh\nexit 0\n")
            downloader.chmod(0o700)
            task["direction"] = "download"
            task["source"], task["destination"] = task["destination"], task["source"]
            cmd = agent.build_real_command(task)
            for key, expected in {"tcp-download-policy":"auto", "final-verify-policy":"full",
                                  "tls-mode":"required", "data-tls-mode":"required",
                                  "auth-mode":"token", "checksum":"crc32c", "connections":"2"}.items():
                self.assertEqual(cmd[cmd.index("--"+key)+1], expected)

    def test_real_policy_waits_for_backend_summary(self):
        spec = importlib.util.spec_from_file_location("cpnetflux_agent_under_test", AGENT)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        agent = object.__new__(module.Agent)
        task = {
            "actual_mode": "unknown", "actual_scheduler": "unknown",
            "actual_range_policy": "unknown",
            "effective_policy": agent.pending_policy(),
        }
        agent.apply_real_policy(task, {})
        self.assertEqual(task["actual_mode"], "unknown")
        self.assertEqual(task["effective_policy"]["resolution"], "pending")
        self.assertEqual(task["effective_policy"]["control_tls"], "unknown")
        agent.apply_real_policy(task, {
            "result": "pass", "actual_transport": "v3",
            "actual_file_scheduling": "dynamic", "checksum_algorithm": "crc32c",
            "resume": True, "connections": 1, "link_set_accepted_links":1,
            "control_tls_verified":True,"data_tls_verified":True,
        })
        self.assertEqual(task["actual_mode"], "v3")
        self.assertEqual(task["actual_scheduler"], "dynamic_ring")
        self.assertEqual(task["effective_policy"]["resolution"], "resolved")
        self.assertEqual(task["effective_policy"]["checksum"], "crc32c")
        self.assertEqual(task["effective_policy"]["control_tls"], "verified")
        agent.apply_real_policy(task, {"result": "failed"})
        self.assertEqual(task["actual_mode"], "unknown")
        self.assertEqual(task["effective_policy"]["resolution"], "pending")

    def test_real_profile_rejects_placeholder_and_auth_probe_command(self):
        spec = importlib.util.spec_from_file_location("cpnetflux_agent_probe", AGENT)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        agent = object.__new__(module.Agent)
        agent.args = type("Args", (), {"demo": False})()
        agent.core_bin_dir = Path("/opt/cpnetflux/bin")
        agent.core_binary = lambda name: str(agent.core_bin_dir / name)
        profile = {
            "node_id": "n1",
            "host": "node.example",
            "control_port": 22310,
            "ca_path": "/etc/cpnetflux/ca.pem",
            "auth_mode": "token",
            "credential_ref": "file:/home/user/.config/cpnetflux/token",
        }
        command = agent.auth_probe_command(profile)
        self.assertIn("cpnetflux-auth-probe", command[0])
        self.assertIn("--auth-probe", command)
        self.assertNotIn("token-value", command)
        self.assertEqual(command[command.index("--auth-token-file") + 1], "/home/user/.config/cpnetflux/token")

    def test_real_connection_test_reports_authenticated_without_claiming_ready(self):
        spec = importlib.util.spec_from_file_location("cpnetflux_agent_connection", AGENT)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        agent = object.__new__(module.Agent)
        agent.args = type("Args", (), {"demo": False})()
        profile = {"node_id": "n1"}
        agent.profile_for = lambda endpoint: profile
        agent.run_auth_probe = lambda current: ({
            "dns_control_port": "passed",
            "tls_identity": "passed",
            "login": "passed",
            "capabilities": "passed",
            "authentication": "authenticated",
            "error": "",
        }, "")
        reply = agent.dispatch("node.testConnection", {"node_id": "n1"}, None)
        self.assertFalse(reply["ready"])
        self.assertEqual(reply["authentication"], "authenticated")
        self.assertEqual(reply["checks"]["login"]["state"], "passed")
        self.assertEqual(reply["checks"]["directory_permission"]["state"], "unsupported")
        self.assertEqual(reply["checks"]["data_port"]["state"], "unsupported")

    def test_profile_secrets_and_real_probe_unsupported(self):
        profile = next(v["message"]["params"] for v in FIXTURES["valid"] if v["name"] == "profile.create")
        p = json.loads(json.dumps(profile)); p["profile"]["token"] = "forbidden-secret"
        self.assertEqual(self.p.call("profile.create", p)["error"]["code"], -32602)
        self.p.call("profile.create", profile)
        self.assertNotIn("forbidden-secret", (self.state/"state.json").read_text())
        reply = self.p.call("node.testConnection", {"node_id":"n1", "root_id":"home", "path":"", "access":"read"})["result"]
        self.assertFalse(reply["ready"])
        self.assertTrue(all(c["state"] == "unsupported" for c in reply["checks"].values()))
        self.assertEqual(self.p.call("directory.list", {"node_id":"n1", "root_id":"home", "path":"", "cursor":None, "limit":100})["error"]["data"]["code"], "unsupported")

if __name__ == "__main__": unittest.main(verbosity=2)
