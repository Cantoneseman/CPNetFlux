#!/usr/bin/env python3
"""Measure one managed 5 GiB mTLS upload and download from each R770 node."""

import json
import os
from pathlib import Path
import shlex
import stat
import subprocess
import sys
import time

os.environ["CPNETFLUX_HEADROOM_RUN"] = "2026-12-07-r770-large-file-headroom-mtls-02"
import run_r770_large_file_headroom as headroom

annual, node, rx, diag = headroom.annual, headroom.node, headroom.rx, headroom.diag
SITE = rx.baseline.PROJECT / "tools/site/cpnetflux_site.py"
AGENT, CONTROL, DATA = 55470, 45596, 61350
diag.EXPERIMENT_PORTS = frozenset((AGENT, CONTROL, *range(DATA, DATA + 512)))
diag.DATA_PORTS = frozenset(range(DATA, DATA + 512))
MODES = ("managed-upload", "managed-download")
original_args = node.service_args
original_download = node.cp_download_mode


def argv(host, *args):
    command = ["python3", "-B", str(Path(__file__).resolve()), "node", *map(str, args)]
    if host == 1:
        return command
    return ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "r770-2",
            shlex.join(command)]


annual.argv = argv


def site(*args):
    return ["python3", "-B", str(SITE), "--state-dir", str(node.CRED / "site"), *map(str, args)]


def service_args(mode, label):
    if mode != "mmap":
        return original_args(mode, label)
    if label == "agent":
        return site("serve"), rx.baseline.environment(), AGENT
    return site("start-v3", "--root", node.ROOT, "--v3-key", node.CRED / "v3.key",
                "--bin-dir", node.BUILD), rx.baseline.environment(), CONTROL


def command(*argv):
    return subprocess.check_output(argv, text=True, timeout=20).strip()


def make_identity():
    if {AGENT, CONTROL, *range(DATA, DATA + 512)} & {
        int(line.split()[3].rsplit(":", 1)[-1])
        for line in command("ss", "-Hltn").splitlines()
    }:
        raise RuntimeError("managed experiment port already bound")
    node.CRED.mkdir(mode=0o700)
    name = f"r770-{node.HOST}.headroom-test.cpnetflux.invalid"
    certificate, key = node.CRED / "v3.crt", node.CRED / "v3.key"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt",
                    "ec_paramgen_curve:P-256", "-noenc", "-keyout", key, "-days", "2",
                    "-subj", "/CN=" + name, "-addext", "subjectAltName=DNS:" + name,
                    "-addext", "extendedKeyUsage=serverAuth,clientAuth",
                    "-addext", "basicConstraints=critical,CA:FALSE", "-out", certificate],
                   check=True, capture_output=True)
    key.chmod(0o600)
    identity = json.loads(command(*site("init", "--name", f"R770-{node.HOST}", "--agent-ip",
                                        node.IP, "--agent-port", AGENT, "--v3-ip", node.IP,
                                        "--v3-port", CONTROL, "--data-port-base", DATA, "--tls-name",
                                        name, "--v3-certificate", certificate)))
    card = node.CRED / "our-card.json"
    command(*site("export-card", card))
    return {"site_id": identity["site_id"], "fingerprint": identity["fingerprint"],
            "card": card.read_text()}


def import_card(identity):
    card = node.CRED / "peer-card.json"
    card.write_text(identity["card"])
    result = json.loads(command(*site("import-card", card, "--fingerprint", identity["fingerprint"])))
    if result["site_id"] != identity["site_id"]:
        raise ValueError("verified site identity does not match the exchanged receipt")
    (node.CRED / "peer-id").write_text(result["site_id"])
    return result


def client(mode, label, peer):
    if int(peer) != 3 - node.HOST:
        raise ValueError("unexpected transfer peer")
    destination = node.slot(label)
    summary = node.OUT / (label + ".summary.json")
    other = (node.CRED / "peer-id").read_text()
    upload = mode == "managed-upload"
    argv = site("transfer", other, "--direction", "upload" if upload else "download",
                "--alias", "inbox" if upload else "results",
                "--local-dir", node.slot("source") if upload else destination,
                "--bin-dir", node.BUILD, "--v3-key", node.CRED / "v3.key",
                "--timeout-ms", "45000", "--json-summary", summary)
    proc, row = node.run_client(argv, rx.baseline.environment())
    (node.OUT / (label + ".client.log")).write_text(proc.stdout + "\n" + proc.stderr)
    row["summary"] = json.loads(summary.read_text()) if summary.exists() else {}
    return row


def managed_sha(label):
    path = node.slot(label) / "f000000.bin"
    result = rx.sha(path)
    candidates = [path.with_name(path.name + suffix) for suffix in
                  (".cpnetflux.manifest", ".cpnetflux.download.manifest")]
    manifest, = [candidate for candidate in candidates if candidate.is_file()]
    result["verified_chunks"] = rx.verify_chunks(manifest.read_text(), node.SIZE)
    return result


def remove_download_manifest(label):
    rx.baseline.owned(node.ROOT, label)
    path = node.ROOT / (label + ".cpnetflux.tree.download.manifest")
    try:
        mode = path.lstat()
    except FileNotFoundError:
        return
    if not stat.S_ISREG(mode.st_mode) or mode.st_uid != os.getuid() or mode.st_nlink != 1:
        raise RuntimeError("foreign managed tree manifest")
    path.unlink()


def managed_clean():
    if not all(node.stop(label) for label in ("managed", "agent")):
        raise RuntimeError("managed listener cleanup failed")
    if node.ROOT.exists():
        remove_download_manifest(f"r{node.HOST}-managed-download")
    result = node.clean()
    result["managed_ports_empty"] = not {
        int(line.split()[3].rsplit(":", 1)[-1]) for line in command("ss", "-Hltn").splitlines()
    }.intersection(diag.EXPERIMENT_PORTS)
    return result


def node_main(action, args):
    actions = {
        "make-identity": make_identity,
        "import-card": lambda value: import_card(json.loads(value)),
        "site": lambda *parts: json.loads(command(*site(*parts))),
        "managed-sha": managed_sha,
        "remove-download-manifest": remove_download_manifest,
        "managed-clean": managed_clean,
    }
    if action in actions:
        node.emit(actions[action](*args))
        return 0
    if action == "cp-client" and args[0] in MODES:
        node.emit(client(*args))
        return 0
    node.service_args = service_args
    return headroom.node_main(action, args)


def sample(initiator, mode, sources):
    upload = mode == "managed-upload"
    sender = initiator if upload else 3 - initiator
    receiver = 3 - sender
    label = f"r{initiator}-{mode}"
    row = {"label": label, "sender": sender, "receiver": receiver, "decision": "rejected"}
    row["before"] = before = annual.both("snapshot")
    try:
        result = annual.transfer(label, mode, sender, receiver)
        after = annual.both("snapshot")
        row.update(result=result, before=before, after=after)
        summary = result["summary"]
        expected = dict(result="pass", actual_transport="v3", data_transport="tcp",
                        data_connect_count=1, bytes_transferred=node.SIZE, completed_files=1,
                        failed_files=0, control_tls_verified=True, data_tls_verified=True,
                        checksum_algorithm="crc32c")
        if result["returncode"] or any(summary.get(key) != value for key, value in expected.items()):
            raise ValueError({key: summary.get(key) for key in expected})
        lane, = summary["lane_endpoints"]
        if (lane["data_local_address"], lane["data_peer_address"]) != (
                f"192.168.100.{initiator}", f"192.168.100.{3 - initiator}"):
            raise ValueError("managed data lane binding mismatch")
        target = annual.call(receiver, "managed-sha", "inbox" if upload else label)
        row["target"] = target
        if (target["bytes"], target["sha256"], target["verified_chunks"]) != (
                node.SIZE, sources[sender]["sha256"], node.SIZE // rx.MIB):
            raise ValueError("managed target integrity mismatch")
        gates, errors = {}, []
        for host in annual.HOSTS:
            records = headroom.samples_for(label, host)
            gates[host] = annual.socket_gate(records, host, label, expected_data_streams=1)
            net = rx.comparable(before[host], after[host], traffic=True)
            row.setdefault("network", {})[host] = net
            errors.extend(net[0] + gates[host]["errors"])
            readings = [item["resource"] for item in records if item["kind"] == "sample"]
            if not readings:
                raise ValueError("managed sample lacks resource readings")
            errors.extend(sorted({reason for reading in readings
                                  for reason in rx.violations(before[host], reading)}))
        row.update(socket_gate=gates, errors=errors, gbps=node.SIZE * 8e-9 / result["seconds"])
        errors.extend(annual.socket_pair_errors(gates))
        if not errors:
            row["decision"] = "accepted"
    except Exception as exc:
        row["error"] = str(exc)
    finally:
        if not upload:
            try:
                row["target_removed"] = annual.call(receiver, "remove", label)
                annual.call(receiver, "remove-download-manifest", label)
            except Exception as error:
                row["decision"] = "rejected"
                row["cleanup"] = str(error)
        annual.record(label, row)
    return {key: row[key] for key in ("label", "decision", "gbps", "errors", "error") if key in row}


def main(commit):
    node.cp_download_mode = lambda mode: mode == "managed-download" or original_download(mode)
    initial = annual.prepare_preflight(commit)
    prepared, rows, cleanup = [], [], {}
    try:
        for host in annual.HOSTS:
            annual.call(host, "prepare")
            prepared.append(host)
        identities = {host: annual.call(host, "make-identity") for host in prepared}
        for host in prepared:
            annual.call(host, "import-card", json.dumps(identities[3-host]))
        annual.call(2, "service", "mmap", "agent")
        annual.call(1, "site", "confirm-peer", identities[2]["site_id"])
        sources = {}
        for host in prepared:
            sources[host] = annual.call(host, "seed", node.SIZE)
            if sources[host]["bytes"] != node.SIZE or sources[host]["violations"]:
                raise RuntimeError("managed source admission failed")
            annual.call(host, "mkdir", "inbox")
            for direction, alias, folder in (("upload", "inbox", "inbox"),
                                            ("download", "results", "source")):
                annual.call(host, "site", "grant", identities[3-host]["site_id"], "--direction",
                            direction, "--alias", alias, "--root", node.slot(folder),
                            "--valid-for", 3600)
            annual.call(host, "service", "mmap", "managed")
        annual.record("sources", sources)
        for host in prepared:
            for mode in MODES:
                row = sample(host, mode, sources)
                rows.append(row)
                print(json.dumps(row), flush=True)
    finally:
        for host in prepared:
            try:
                cleanup[host] = annual.call(host, "managed-clean")
                cleanup[host]["identity_unchanged"] = initial[host] == annual.call(host, "identity")
            except Exception as exc:
                cleanup[host] = {"error": str(exc)}
        annual.record("postflight", {"rows": rows, "cleanup": cleanup})
    keys = ("payload_removed", "credential_removed", "listeners_empty", "managed_ports_empty",
            "identity_unchanged")
    if set(cleanup) != set(annual.HOSTS) or any(
            not all(item.get(key) for key in keys) for item in cleanup.values()):
        raise RuntimeError("managed postflight cleanup failed")


if __name__ == "__main__":
    os.umask(0o077)
    if sys.argv[1] == "node":
        sys.exit(node_main(sys.argv[2], sys.argv[3:]))
    if sys.argv[1] != "run":
        sys.exit("expected run or node")
    main(sys.argv[2])
