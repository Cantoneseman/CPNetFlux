#!/usr/bin/env python3
"""Same-origin Starlight directory transfer API backed by managed CPNetFlux V3."""

import argparse
from contextlib import closing, contextmanager
import fcntl
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import mimetypes
import os
from pathlib import Path
import re
import signal
import socket
import socketserver
import sqlite3
import stat
import subprocess
import sys
import threading
import time
from urllib.parse import urlsplit
import uuid

PREFIX = "/api/cpnetflux/v1"
NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,62}")
IDENTITY = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.:@-]{0,127}")
KEY = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.:-]{0,127}")
TASK = re.compile(r"/transfers/([0-9a-f]{32})(/cancel)?")
FILES = frozenset(("index.html", "api.js", "cpnetflux-transfer.js", "preview.js", "preview.css",
                   "styles.js", "mock.js", "contract.json"))
FIELDS = frozenset(("source_id", "source_path", "destination_id", "destination_path"))
ERRORS = {
    "authentication_required": "需要有效的平台身份",
    "forbidden": "当前身份无权访问该位置或执行此操作",
    "invalid_request": "请求格式无效",
    "invalid_path": "目录不符合授权位置的路径规则",
    "invalid_route": "请选择一个平台位置和一个受管站点位置",
    "not_found": "未找到任务或接口",
    "idempotency_conflict": "此提交标识已用于另一项请求",
    "not_cancellable": "只有排队中的任务可以取消",
    "destination_uncertain": "目标有一项未核验的中断任务，请联系管理员",
    "configuration_changed": "任务的位置配置已变更，请重新提交",
    "service_unavailable": "传输服务暂不可用",
    "transfer_failed": "V3 传输失败，请联系管理员核对任务证据",
    "transfer_timeout": "V3 任务超过执行时间，需核对目标状态",
    "checksum_mismatch": "V3 校验失败",
    "invalid_summary": "V3 退出后缺少有效的完成摘要",
    "restart_uncertain": "服务中断，任务终态待管理员核验",
}


class ApiError(Exception):
    def __init__(self, status, code):
        self.status = status
        self.code = code
        super().__init__(ERRORS[code])


def error_body(code):
    return {"code": code, "message": ERRORS[code]}


def fail(status, code):
    raise ApiError(status, code)


def config_path(value):
    path = Path(value)
    if not path.is_absolute() or ".." in path.parts:
        raise ValueError("configuration paths must be absolute and normalized")
    return path


def private_dir(path):
    path.mkdir(mode=0o700, exist_ok=True)
    info = path.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.geteuid() or info.st_mode & 0o077:
        raise ValueError(f"private adapter directory required: {path}")


class Config:
    def __init__(self, path):
        cfg = json.loads(path.read_text(encoding="utf-8"))
        self.state = config_path(cfg["state_dir"])
        self.site_cli = config_path(cfg["site_cli"])
        self.site_state = config_path(cfg["site_state_dir"])
        self.bin_dir = config_path(cfg["bin_dir"])
        self.key = config_path(cfg["v3_key"])
        self.web = config_path(cfg["web_dir"]) if "web_dir" in cfg else None
        self.site_lanes = cfg.get("site_lanes", 1)
        if type(self.site_lanes) is not int or self.site_lanes not in (1, 4):
            raise ValueError("site_lanes must be 1 or 4")
        self.timeout = cfg.get("timeout_seconds", 300)
        if type(self.timeout) is not int or not 1 <= self.timeout <= 86400:
            raise ValueError("timeout_seconds outside 1–86400")
        self.worker_env = {name: value for name, value in os.environ.items()
                           if name in ("PATH", "LANG", "LC_ALL", "LC_CTYPE", "TZ")}
        self.locations = cfg["locations"]
        for name, item in self.locations.items():
            if not NAME.fullmatch(name) or not isinstance(item["label"], str) or not item["label"]:
                raise ValueError("invalid location id or label")
            if set(item) == {"label", "root"}:
                root = config_path(item["root"])
                if root == Path("/") or root.resolve(strict=True) != root or not root.is_dir():
                    raise ValueError("local root must be a canonical directory below /")
                if any(root.is_relative_to(path) or path.is_relative_to(root)
                       for path in (self.state, self.site_state, self.key, self.bin_dir, self.site_cli)):
                    raise ValueError("data and service paths must be disjoint")
            elif (set(item) != {"label", "site_id", "alias"}
                  or not NAME.fullmatch(item["site_id"]) or not NAME.fullmatch(item["alias"])):
                raise ValueError("invalid managed site or alias")
        self.principals = {}
        for item in cfg["principals"]:
            key = (item["tenant"], item["subject"])
            if not all(IDENTITY.fullmatch(part) for part in key) or key in self.principals:
                raise ValueError("invalid or duplicate principal")
            for name in ("sources", "destinations"):
                if not isinstance(item[name], list) or not set(item[name]) <= self.locations.keys():
                    raise ValueError("principal must reference configured locations")
            self.principals[key] = (item["sources"], item["destinations"])
        self.demo = tuple(cfg.get("loopback_principal", ()))
        self.origin = cfg.get("public_origin")
        if self.origin is not None:
            origin = urlsplit(self.origin)
            if (origin.scheme != "https" or not origin.hostname or origin.username is not None
                    or origin.path or origin.query or origin.fragment):
                raise ValueError("public_origin must be an HTTPS origin")

    def options(self, principal):
        def describe(ids):
            return [{"id": name, "label": self.locations[name]["label"],
                     "allows_relative_path": "root" in self.locations[name]} for name in ids]

        sources, destinations = self.principals[principal]
        return {"sources": describe(sources), "destinations": describe(destinations),
                "capabilities": {"cancel": True}}

    def plan(self, principal, request):
        if principal not in self.principals:
            fail(403, "forbidden")
        sources, destinations = self.principals[principal]
        if request["source_id"] not in sources or request["destination_id"] not in destinations:
            fail(403, "forbidden")
        source = self.locations[request["source_id"]]
        dest = self.locations[request["destination_id"]]
        if ("root" in source) == ("root" in dest):
            fail(400, "invalid_route")
        upload = "root" in source
        local, remote = (source, dest) if upload else (dest, source)
        local_field, remote_field = ("source_path", "destination_path") if upload else (
            "destination_path", "source_path")
        if request[remote_field]:
            fail(400, "invalid_path")
        direction = "upload" if upload else "download"
        directory = local_directory(Path(local["root"]), request[local_field], direction)
        plan = {"direction": direction, "directory": str(directory), "site": remote["site_id"],
                "alias": remote["alias"]}
        if self.site_lanes > 1:
            plan["site_lanes"] = self.site_lanes
        return plan


def normalized_request(body):
    if (not isinstance(body, dict) or body.keys() != FIELDS
            or not all(isinstance(value, str) for value in body.values())):
        fail(400, "invalid_request")
    for name in ("source_id", "destination_id"):
        if not NAME.fullmatch(body[name]):
            fail(400, "invalid_request")
    for name in ("source_path", "destination_path"):
        value = body[name]
        if (len(value) > 1024 or any(ord(c) < 32 or 127 <= ord(c) <= 159 for c in value)
                or any(0xd800 <= ord(c) <= 0xdfff for c in value) or "\\" in value
                or (value and any(part in ("", ".", "..") for part in value.split("/")))):
            fail(400, "invalid_path")
    return body


def local_directory(root, relative, direction):
    current = root
    parts = relative.split("/") if relative else []
    try:
        if root.resolve(strict=True) != root or not root.is_dir():
            fail(400, "invalid_path")
        for index, part in enumerate(parts):
            current = current / part
            try:
                mode = current.lstat().st_mode
            except FileNotFoundError:
                if direction == "download" and index == len(parts) - 1:
                    break
                raise
            if not stat.S_ISDIR(mode):
                fail(400, "invalid_path")
        manifest = current.with_name(current.name + ".cpnetflux.tree." + direction + ".manifest")
        try:
            if not stat.S_ISREG(manifest.lstat().st_mode):
                fail(400, "invalid_path")
        except FileNotFoundError:
            pass
    except (OSError, RuntimeError, ValueError):
        fail(400, "invalid_path")
    return current


def destination_for(plan):
    if plan["direction"] == "upload":
        return json.dumps(["remote", plan["site"], plan["alias"]])
    return json.dumps(["local", plan["directory"]])


def snapshot(row):
    total = row["bytes_total"]
    return {
        "id": row["id"], "state": row["state"], "source_label": row["source_label"],
        "destination_label": row["destination_label"], "bytes_done": total, "bytes_total": total,
        "verification": {"status": "verified", "algorithm": "crc32c"} if total is not None else None,
        "error": error_body(row["error"]) if row["error"] else None,
        "can_cancel": row["state"] == "queued",
    }


class Jobs:
    def __init__(self, cfg, lock):
        self.cfg = cfg
        self.lock = lock
        self.db = cfg.state / "transfers.sqlite3"
        self.evidence = cfg.state / "runs"
        private_dir(self.evidence)
        self.stopping = threading.Event()
        self.wakeup = threading.Event()
        with self.connection() as con:
            con.execute("PRAGMA journal_mode=WAL")
            con.execute("""CREATE TABLE IF NOT EXISTS jobs (
                id TEXT PRIMARY KEY, tenant TEXT, subject TEXT, request_key TEXT, request TEXT,
                source_label TEXT, destination_label TEXT, plan TEXT, target TEXT,
                state TEXT, bytes_total INTEGER, error TEXT, UNIQUE(tenant, subject, request_key)
            )""")
            con.execute("CREATE INDEX IF NOT EXISTS jobs_state ON jobs (state)")
            con.execute("CREATE INDEX IF NOT EXISTS jobs_error ON jobs (error)")
            con.execute("UPDATE jobs SET state='failed', error='restart_uncertain' WHERE state='running'")

    @contextmanager
    def connection(self, write=False):
        with closing(sqlite3.connect(self.db, timeout=5)) as con, con:
            con.row_factory = sqlite3.Row
            if write:
                con.execute("BEGIN IMMEDIATE")
            yield con

    @staticmethod
    def selected(con, owner, task_id):
        row = con.execute("SELECT * FROM jobs WHERE tenant=? AND subject=? AND id=?",
                          (*owner, task_id)).fetchone()
        if row is None:
            fail(404, "not_found")
        return row

    def get(self, owner, task_id):
        with self.connection() as con:
            return snapshot(self.selected(con, owner, task_id))

    def list(self, owner):
        with self.connection() as con:
            rows = con.execute("SELECT * FROM jobs WHERE tenant=? AND subject=? "
                               "ORDER BY rowid DESC LIMIT 100", owner)
            return {"items": [snapshot(row) for row in rows]}

    @staticmethod
    def check_target(con, target):
        pending = con.execute("SELECT target FROM jobs WHERE error IN "
                              "('restart_uncertain','transfer_timeout')")
        current = json.loads(target)
        for row in pending:
            other = json.loads(row["target"])
            if other == current:
                fail(409, "destination_uncertain")
            if current[0] == other[0] == "local":
                left, right = Path(current[1]), Path(other[1])
                if left.is_relative_to(right) or right.is_relative_to(left):
                    fail(409, "destination_uncertain")

    def create(self, owner, key, body):
        body = normalized_request(body)
        request = json.dumps(body, sort_keys=True)
        with self.connection(write=True) as con:
            old = con.execute("SELECT * FROM jobs WHERE tenant=? AND subject=? AND request_key=?",
                              (*owner, key)).fetchone()
            if old:
                if old["request"] != request:
                    fail(409, "idempotency_conflict")
                return snapshot(old)
            plan = self.cfg.plan(owner, body)
            target = destination_for(plan)
            self.check_target(con, target)
            if con.execute("SELECT count(*) FROM jobs WHERE state='queued'").fetchone()[0] >= 128:
                fail(503, "service_unavailable")
            task_id = uuid.uuid4().hex
            labels = []
            for role in ("source", "destination"):
                label = self.cfg.locations[body[role + "_id"]]["label"]
                relative = body[role + "_path"]
                labels.append(label + " / " + relative if relative else label)
            con.execute("""INSERT INTO jobs VALUES
                (?, ?, ?, ?, ?, ?, ?, ?, ?, 'queued', NULL, NULL)""",
                        (task_id, *owner, key, request, *labels, json.dumps(plan), target))
            created = snapshot(self.selected(con, owner, task_id))
        self.wakeup.set()
        return created

    def cancel(self, owner, task_id):
        with self.connection(write=True) as con:
            row = self.selected(con, owner, task_id)
            if row["state"] == "queued":
                con.execute("UPDATE jobs SET state='cancelled' WHERE id=?", (task_id,))
            elif row["state"] != "cancelled":
                fail(409, "not_cancellable")
            return snapshot(self.selected(con, owner, task_id))

    def claim(self):
        with self.connection(write=True) as con:
            row = con.execute("SELECT * FROM jobs WHERE state='queued' ORDER BY rowid LIMIT 1").fetchone()
            if row is not None:
                con.execute("UPDATE jobs SET state='running' WHERE id=?", (row["id"],))
            return row

    def finish(self, task_id, error=None, total=None):
        with self.connection(write=True) as con:
            con.execute("UPDATE jobs SET state=?, error=?, bytes_total=? WHERE id=? AND state='running'",
                        ("failed" if error else "succeeded", error, total, task_id))

    def serve(self):
        while not self.stopping.is_set():
            try:
                row = self.claim()
                if row is not None:
                    self.execute(row)
                    continue
            except (sqlite3.Error, OSError) as exc:
                print(f"Starlight worker store error: {exc}", file=sys.stderr)
                # Any running row still belongs to this instance until the lock is released.
                # Stop claiming work and let startup reconcile it.
                self.stopping.set()
                break
            self.wakeup.wait(0.5)
            self.wakeup.clear()

    def execute(self, row):
        task_id = row["id"]
        try:
            plan = self.cfg.plan((row["tenant"], row["subject"]), json.loads(row["request"]))
            if plan != json.loads(row["plan"]):
                fail(409, "configuration_changed")
            with self.connection() as con:
                self.check_target(con, row["target"])
        except ApiError as exc:
            self.finish(task_id, exc.code)
            return
        if self.stopping.is_set():
            self.finish(task_id, "restart_uncertain")
            return
        run = self.evidence / task_id
        run.mkdir(mode=0o700)
        summary = run / "summary.json"
        args = [
            sys.executable, str(self.cfg.site_cli), "--state-dir", str(self.cfg.site_state),
            "transfer", plan["site"], "--direction", plan["direction"], "--alias", plan["alias"],
            "--local-dir", plan["directory"], "--bin-dir", str(self.cfg.bin_dir),
            "--v3-key", str(self.cfg.key), "--timeout-ms", str(self.cfg.timeout * 1000),
            "--json-summary", str(summary),
        ]
        if "site_lanes" in plan:
            args.extend(("--site-lanes", str(plan["site_lanes"])))
        try:
            with (run / "worker.log").open("xb") as log:
                with subprocess.Popen(args, cwd=run, env=self.cfg.worker_env, stdin=subprocess.DEVNULL,
                                      stdout=log, stderr=log, start_new_session=True,
                                      pass_fds=(self.lock,)) as proc:
                    status, interrupted = self.wait(proc)
        except OSError as exc:
            print(f"{task_id}: cannot launch V3 worker: {exc}", file=sys.stderr)
            self.finish(task_id, "transfer_failed")
            return
        if interrupted:
            self.finish(task_id, interrupted)
            return
        try:
            with summary.open("rb") as stream:
                raw = stream.read(1024 * 1024 + 1)
            data = json.loads(raw) if len(raw) <= 1024 * 1024 else None
        except (OSError, ValueError):
            data = None
        if status < 0:
            self.finish(task_id, "restart_uncertain")
        elif status != 0:
            code = "transfer_failed"
            if isinstance(data, dict) and data.get("error_code") == "checksum_mismatch":
                code = "checksum_mismatch"
            self.finish(task_id, code)
        elif valid_summary(data, plan):
            self.finish(task_id, total=data["bytes_total"])
        else:
            self.finish(task_id, "invalid_summary")

    def wait(self, proc):
        deadline = time.monotonic() + self.cfg.timeout
        while proc.poll() is None:
            stopped = self.stopping.wait(0.1)
            if stopped or time.monotonic() >= deadline:
                signal_group(proc.pid, signal.SIGTERM)
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    signal_group(proc.pid, signal.SIGKILL)
                    proc.wait()
                return proc.returncode, "restart_uncertain" if stopped else "transfer_timeout"
        return proc.returncode, None


def signal_group(pid, sig):
    try:
        os.killpg(pid, sig)
    except ProcessLookupError:
        pass


def valid_summary(data, plan):
    if not isinstance(data, dict):
        return False
    upload = plan["direction"] == "upload"
    expected = {
        "result": "pass", "direction": plan["direction"], "actual_transport": "v3",
        "data_transport": "tcp", "checksum_algorithm": "crc32c",
        "source": plan["directory"] if upload else plan["alias"],
        "dest": plan["alias"] if upload else plan["directory"],
    }
    if any(data.get(key) != value for key, value in expected.items()):
        return False
    if data.get("control_tls_verified") is not True or data.get("data_tls_verified") is not True:
        return False
    for key in ("file_count", "directory_count", "completed_files", "completed_directories",
                "failed_files", "failed_directories", "changed_files", "bytes_total"):
        value = data.get(key)
        if type(value) is not int or not 0 <= value < (1 << 53):
            return False
    if "site_lanes" in plan:
        lanes = data.get("lane_endpoints")
        if not isinstance(lanes, list) or len(lanes) != plan["site_lanes"]:
            return False
        if any(not isinstance(lane, dict) or type(lane.get("channel_index")) is not int or
               type(lane.get("data_connections")) is not int or lane["data_connections"] < 1
               for lane in lanes):
            return False
        if {lane["channel_index"] for lane in lanes} != set(range(plan["site_lanes"])):
            return False
    tree_hash = data.get("tree_hash")
    return (data["completed_files"] == data["file_count"]
            and data["completed_directories"] == data["directory_count"]
            and data["failed_files"] == data["failed_directories"] == data["changed_files"] == 0
            and isinstance(tree_hash, str) and re.fullmatch(r"crc32c:[0-9a-fA-F]{8}", tree_hash) is not None)


class ConcurrentServer(socketserver.ThreadingMixIn):

    def __init__(self, address, handler):
        self.slots = threading.BoundedSemaphore(32)
        super().__init__(address, handler)

    def process_request(self, request, address):
        if not self.slots.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, address)
        except BaseException:
            self.slots.release()
            raise

    def process_request_thread(self, request, address):
        request.settimeout(8)
        try:
            super().process_request_thread(request, address)
        finally:
            self.slots.release()


class UnixServer(ConcurrentServer, socketserver.UnixStreamServer):
    pass


class LoopbackServer(ConcurrentServer, HTTPServer):
    pass


class Handler(BaseHTTPRequestHandler):
    server_version = "CPNetFlux"
    sys_version = ""

    def log_message(self, format_string, *args):
        return

    def reply(self, status, payload, content_type="application/json; charset=utf-8"):
        if not isinstance(payload, bytes):
            payload = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; style-src 'self' 'unsafe-inline'; "
                         "object-src 'none'; base-uri 'none'; frame-ancestors 'self'")
        self.end_headers()
        self.wfile.write(payload)

    def header(self, name):
        values = self.headers.get_all(name, [])
        if len(values) > 1:
            fail(400, "invalid_request")
        return values[0] if values else None

    def principal(self):
        cfg = self.server.jobs.cfg
        if self.server.demo:
            return cfg.demo
        owner = (self.header("X-CPNetFlux-Tenant"), self.header("X-CPNetFlux-User"))
        if any(not value or not IDENTITY.fullmatch(value) for value in owner):
            fail(401, "authentication_required")
        if owner not in cfg.principals:
            fail(403, "forbidden")
        return owner

    def protect_origin(self):
        cfg = self.server.jobs.cfg
        origin = self.header("Origin")
        if self.server.demo:
            host = self.header("Host") or ""
            if not re.fullmatch(r"(127\.0\.0\.1|localhost)(:[0-9]{1,5})?", host):
                fail(403, "forbidden")
            expected = "http://" + host
        else:
            expected = cfg.origin
        if self.command == "POST":
            if (origin is not None and origin != expected) or self.header("Sec-Fetch-Site") in (
                    "cross-site", "same-site"):
                fail(403, "forbidden")

    def body(self):
        length = self.header("Content-Length")
        if (self.header("Transfer-Encoding") is not None or length is None
                or not re.fullmatch(r"[0-9]{1,5}", length) or not 0 < int(length) <= 8192
                or self.headers.get_content_type() != "application/json"):
            fail(400, "invalid_request")
        try:
            return json.loads(self.rfile.read(int(length)).decode("utf-8"))
        except (ValueError, UnicodeError):
            fail(400, "invalid_request")

    def route(self):
        self.protect_origin()
        path = urlsplit(self.path).path
        cfg = self.server.jobs.cfg
        api_path = path.removeprefix(PREFIX) if path.startswith(PREFIX + "/") else None
        if api_path is None:
            name = "index.html" if path == "/" else path.removeprefix("/")
            if self.command == "GET" and cfg.web is not None and name in FILES:
                self.reply(200, (cfg.web / name).read_bytes(), mimetypes.guess_type(name)[0])
                return
            fail(404, "not_found")
        owner = self.principal()
        jobs = self.server.jobs
        if self.command == "GET":
            if api_path == "/options":
                self.reply(200, cfg.options(owner))
                return
            if api_path == "/transfers":
                self.reply(200, jobs.list(owner))
                return
        match = TASK.fullmatch(api_path)
        if self.command == "POST":
            if api_path == "/transfers":
                key = self.header("Idempotency-Key")
                if not key or not KEY.fullmatch(key):
                    fail(400, "invalid_request")
                self.reply(202, jobs.create(owner, key, self.body()))
                return
            if match and match[2]:
                if (self.header("Content-Length") not in (None, "0")
                        or self.header("Transfer-Encoding") is not None):
                    fail(400, "invalid_request")
                self.reply(200, jobs.cancel(owner, match[1]))
                return
        elif match and not match[2]:
            self.reply(200, jobs.get(owner, match[1]))
            return
        fail(404, "not_found")

    def handle_api(self):
        try:
            self.route()
        except ApiError as exc:
            self.reply(exc.status, {"error": error_body(exc.code)})
        except (TimeoutError, ConnectionError):
            return
        except (OSError, sqlite3.Error, ValueError) as exc:
            print(f"Starlight request error: {exc}", file=sys.stderr)
            self.reply(503, {"error": error_body("service_unavailable")})

    do_GET = handle_api
    do_POST = handle_api


def unix_server(path):
    parent = path.parent.lstat()
    if (not stat.S_ISDIR(parent.st_mode) or parent.st_uid != os.geteuid()
            or parent.st_mode & 0o022 or path.parent.resolve(strict=True) != path.parent):
        raise ValueError("socket directory must be owned by the adapter and writable only by its owner")
    try:
        info = path.lstat()
    except FileNotFoundError:
        pass
    else:
        if not stat.S_ISSOCK(info.st_mode) or info.st_uid != os.geteuid():
            raise ValueError("socket path already exists")
        with socket.socket(socket.AF_UNIX) as probe:
            probe.settimeout(1)
            try:
                probe.connect(str(path))
            except ConnectionRefusedError:
                path.unlink()
            else:
                raise ValueError("socket already in use")
    server = UnixServer(str(path), Handler)
    path.chmod(0o660)
    return server


def run(args):
    os.umask(0o077)
    cfg = Config(args.config)
    private_dir(cfg.state)
    lock = os.open(cfg.state / "adapter.lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    try:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise ValueError("adapter state already in use") from None
        if args.loopback_port is not None:
            if cfg.demo not in cfg.principals:
                raise ValueError("loopback mode requires an explicit configured principal")
            server = LoopbackServer(("127.0.0.1", args.loopback_port), Handler)
            path = None
        else:
            path = config_path(str(args.unix_socket))
            server = unix_server(path)
        try:
            jobs = Jobs(cfg, lock)
            server.jobs = jobs
            server.demo = path is None
            server.timeout = 0.25
            for sig in (signal.SIGINT, signal.SIGTERM):
                signal.signal(sig, lambda *_: jobs.stopping.set())
            worker = threading.Thread(target=jobs.serve, name="v3-worker")
            worker.start()
            try:
                while not jobs.stopping.is_set():
                    server.handle_request()
            finally:
                jobs.stopping.set()
                jobs.wakeup.set()
                worker.join()
        finally:
            server.server_close()
            if path is not None:
                path.unlink(missing_ok=True)
    finally:
        # Close only. An orphaned V3 process keeps the inherited file description locked.
        os.close(lock)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, required=True)
    endpoint = parser.add_mutually_exclusive_group(required=True)
    endpoint.add_argument("--unix-socket", type=Path)
    endpoint.add_argument("--loopback-port", type=int)
    try:
        run(parser.parse_args())
    except (OSError, ValueError, TypeError, KeyError, sqlite3.Error) as exc:
        print(f"cpnetflux-starlight: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
