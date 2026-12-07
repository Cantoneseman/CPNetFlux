from contextlib import closing
import http.client
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from concurrent.futures import ThreadPoolExecutor

SERVICE = Path(__file__).with_name("cpnetflux_starlight.py")
PREFIX = "/api/cpnetflux/v1"
OWNER = {"X-CPNetFlux-Tenant": "center", "X-CPNetFlux-User": "alice"}
OTHER = dict(OWNER, **{"X-CPNetFlux-User": "bob"})
REQUEST = dict(source_id="local", source_path="source", destination_id="remote",
               destination_path="")
WORKER = """
import argparse
import json
from pathlib import Path
import time
p = argparse.ArgumentParser()
p.add_argument('--state-dir')
p.add_argument('action')
p.add_argument('site')
p.add_argument('--site-lanes', type=int, default=1)
for name in ('direction', 'alias', 'local-dir', 'timeout-ms', 'bin-dir', 'v3-key', 'json-summary'):
    p.add_argument('--' + name)
a = p.parse_args()
root = Path(a.state_dir).parent
(root / 'launches').open('a').write(a.local_dir + '\\n')
while (root / 'hold').exists():
    time.sleep(.025)
if Path(a.local_dir).name == 'missing-summary':
    raise SystemExit(0)
Path(a.json_summary).write_text(json.dumps(dict(
    result='pass', direction=a.direction, source=a.local_dir, dest=a.alias,
    actual_transport='v3', data_transport='tcp',
    control_tls_verified=True, data_tls_verified=True, checksum_algorithm='crc32c',
    file_count=2, completed_files=2, failed_files=0, changed_files=0,
    directory_count=1, completed_directories=1, failed_directories=0,
    bytes_total=17, tree_hash='crc32c:b1ce0077',
    lane_endpoints=[dict(channel_index=index, data_connections=1) for index in
                    range(1 if Path(a.local_dir).name == 'partial-lanes' else a.site_lanes)])))
"""

class UnixHttp(http.client.HTTPConnection):
    def __init__(self, path):
        super().__init__("localhost", timeout=3)
        self.path = path

    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(3)
        self.sock.connect(str(self.path))


class AdapterTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for directory in ("data/source", "data/missing-summary", "state", "site", "run"):
            (self.root / directory).mkdir(mode=0o700, parents=True)
        (self.root / "data/escape").symlink_to(self.root / "site")
        (self.root / "site/worker.py").write_text(WORKER)
        self.sock = self.root / "run/service.sock"
        self.config = self.root / "config.json"
        self.config.write_text(json.dumps({
            "state_dir": str(self.root / "state"),
            "site_cli": str(self.root / "site/worker.py"),
            "site_state_dir": str(self.root / "site"), "bin_dir": str(self.root / "site"),
            "v3_key": str(self.root / "site/key"),
            "locations": {
                "local": {"label": "Local", "root": str(self.root / "data")},
                "remote": {"label": "Remote", "site_id": "R2", "alias": "authorized"}
            },
            "principals": [
                {"tenant": "center", "subject": "alice", "sources": ["local", "remote"],
                 "destinations": ["local", "remote"]},
                {"tenant": "center", "subject": "bob", "sources": [], "destinations": []}
            ]
        }))
        self.start()

    def start(self):
        self.proc = subprocess.Popen([sys.executable, SERVICE, "--config", self.config,
                                      "--unix-socket", self.sock], stderr=subprocess.PIPE)
        self.addCleanup(self.stop, self.proc)
        self.wait(lambda: self.call("GET", "/options")[0] == 200 or self.proc.poll() is not None)
        if self.proc.poll() is not None:
            self.fail(self.proc.communicate()[1].decode())

    @staticmethod
    def stop(proc):
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.communicate(timeout=6)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.communicate()
            raise

    @staticmethod
    def wait(check):
        for _ in range(120):
            try:
                result = check()
                if result:
                    return result
            except (ConnectionError, FileNotFoundError):
                pass
            time.sleep(.025)
        raise AssertionError("condition did not become true")

    def call(self, method, path, body=None, key=None, owner=OWNER):
        headers = dict(owner)
        if body is not None:
            headers["Content-Type"] = "application/json"
        if key is not None:
            headers["Idempotency-Key"] = key
        connection = UnixHttp(self.sock)
        try:
            connection.request(method, PREFIX + path, None if body is None else json.dumps(body),
                               headers)
            response = connection.getresponse()
            return response.status, json.load(response)
        finally:
            connection.close()

    def post(self, key, **fields):
        return self.call("POST", "/transfers", dict(REQUEST, **fields), key)

    def terminal(self, task, state):
        def check():
            snapshot = self.call("GET", "/transfers/" + task["id"])[1]
            return snapshot if snapshot["state"] == state else None
        return self.wait(check)

    def test_auth_paths_and_grant_shape(self):
        self.assertEqual(self.call("GET", "/options", owner={})[0], 401)
        options = self.call("GET", "/options")[1]
        self.assertEqual([p["allows_relative_path"] for p in options["destinations"]],
                         [True, False])
        for path in ("../site", "/tmp", "escape", "source/", "source//x", "a\\b", "a\x00b"):
            self.assertEqual(self.post("invalid", source_path=path)[0], 400, path)
        self.assertEqual(self.post("invalid", destination_path="subdir")[0], 400)
        self.assertEqual(self.post("invalid", destination_id="local")[0], 400)
        self.assertEqual(self.call("POST", "/transfers", REQUEST, "k", OTHER)[0], 403)
        self.assertFalse((self.root / "launches").exists())

    def test_idempotency_cancel_and_ownership(self):
        hold = self.root / "hold"
        hold.touch()
        _, running = self.post("first")
        progress = self.terminal(running, "running")
        self.assertIsNone(progress["bytes_done"])
        self.assertFalse(progress["can_cancel"])
        self.assertEqual(self.call("POST", f"/transfers/{running['id']}/cancel")[0], 409)
        with ThreadPoolExecutor(max_workers=4) as threads:
            replies = list(threads.map(lambda _: self.post("second", source_path="missing-summary"),
                                       range(4)))
        self.assertEqual({status for status, _ in replies}, {202})
        queued = replies[0][1]
        self.assertEqual({task["id"] for _, task in replies}, {queued["id"]})
        self.assertTrue(queued["can_cancel"])
        self.assertEqual(self.post("second")[0], 409)
        path = "/transfers/" + queued["id"]
        self.assertEqual(self.call("GET", path, owner=OTHER)[0], 404)
        self.assertEqual(self.call("GET", "/transfers", owner=OTHER)[1]["items"], [])
        self.assertEqual(self.call("POST", path + "/cancel", owner=OTHER)[0], 404)
        for _ in range(2):
            self.assertEqual(self.call("POST", path + "/cancel")[1]["state"], "cancelled")
        hold.unlink()
        done = self.terminal(running, "succeeded")
        self.assertEqual(done["verification"], {"status": "verified", "algorithm": "crc32c"})
        self.assertEqual(done["bytes_total"], 17)
        self.assertEqual(done["bytes_done"], 17)
        self.stop(self.proc)
        self.start()
        self.assertEqual(self.post("first")[1], done)
        self.assertEqual(self.call("GET", path)[1]["state"], "cancelled")
        self.assertEqual(len((self.root / "launches").read_text().splitlines()), 1)

    def test_deployment_opt_in_requires_summary_for_all_lanes(self):
        self.stop(self.proc)
        cfg = json.loads(self.config.read_text())
        cfg["site_lanes"] = 4
        self.config.write_text(json.dumps(cfg))
        (self.root / "data/partial-lanes").mkdir()
        self.start()
        status, task = self.post("four-lanes")
        self.assertEqual(status, 202)
        self.terminal(task, "succeeded")
        status, task = self.post("partial-lanes", source_path="partial-lanes")
        self.assertEqual(status, 202)
        self.assertEqual(self.terminal(task, "failed")["error"]["code"], "invalid_summary")

    def test_exit_without_evidence_fails(self):
        status, task = self.post("missing", source_path="missing-summary")
        self.assertEqual(status, 202)
        snapshot = self.terminal(task, "failed")
        self.assertIsNone(snapshot["verification"])
        self.assertEqual(snapshot["error"]["code"], "invalid_summary")
        self.assertNotIn(str(self.root), json.dumps(snapshot))

    def test_loopback_rejects_cross_origin_mutations(self):
        cfg = json.loads(self.config.read_text())
        cfg["state_dir"] = str(self.root / "demo-state")
        cfg["loopback_principal"] = ["center", "alice"]
        self.config.write_text(json.dumps(cfg))
        with socket.socket() as candidate:
            candidate.bind(("127.0.0.1", 0))
            port = candidate.getsockname()[1]
        demo = subprocess.Popen([sys.executable, SERVICE, "--config", self.config,
                                 "--loopback-port", str(port)], stderr=subprocess.PIPE)
        self.addCleanup(self.stop, demo)

        def ask(method, path, headers, data=None):
            with closing(http.client.HTTPConnection("127.0.0.1", port, timeout=3)) as connection:
                connection.request(method, PREFIX + path, data, headers)
                response = connection.getresponse()
                return response.status, json.load(response)

        self.wait(lambda: ask("GET", "/options", {})[0] == 200)
        self.assertEqual(ask("GET", "/options", {"Host": "outside.example"})[0], 403)
        headers = {"Content-Type": "application/json", "Idempotency-Key": "other-origin",
                   "Origin": "https://outside.example"}
        self.assertEqual(ask("POST", "/transfers", headers, json.dumps(REQUEST))[0], 403)
        self.assertEqual(ask("GET", "/transfers", {})[1], {"items": []})

    def test_process_death_is_not_replayed(self):
        hold = self.root / "hold"
        hold.touch()
        _, task = self.post("interrupted")
        self.wait(lambda: (self.root / "launches").exists())
        self.proc.kill()
        self.proc.communicate()
        blocked = subprocess.run([sys.executable, SERVICE, "--config", self.config,
                                  "--unix-socket", self.sock], capture_output=True, timeout=3)
        self.assertNotEqual(blocked.returncode, 0)
        self.assertIn(b"already in use", blocked.stderr)
        hold.unlink()
        lock_path = self.root / "state/adapter.lock"
        import fcntl
        with lock_path.open("rb") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
        self.start()
        failed = self.terminal(task, "failed")
        self.assertEqual(failed["error"]["code"], "restart_uncertain")
        self.assertEqual(self.post("interrupted")[1]["id"], task["id"])
        self.assertEqual(self.post("new")[0], 409)
        self.assertEqual(len((self.root / "launches").read_text().splitlines()), 1)


if __name__ == "__main__":
    unittest.main()
