#!/usr/bin/env python3
"""Manage the CPNetFlux site's local identity and bilateral peer records."""

import argparse
import base64
from contextlib import contextmanager
import fcntl
import hashlib
import hmac
import ipaddress
import json
import os
from pathlib import Path
import re
import socket
import ssl
import stat
import subprocess
import sys
import tempfile
import time
import uuid

MAX_CARD_BYTES = 32768
MAX_STATE_BYTES = 4 * 1024 * 1024
PASSIVE_WINDOW = 512
CARD_LIFETIME = 30 * 86400
PEER_LIMIT = 64
FINGERPRINT = re.compile(r"[a-f0-9]{64}")
SITE_ID = re.compile(r"[a-f0-9]{32}")
NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,62}")
TLS_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9.-]{0,252}")
P256_SPKI_HEADER = bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d03010703420004")
PEM = re.compile(r"-----BEGIN CERTIFICATE-----\n[A-Za-z0-9+/=\n]+-----END CERTIFICATE-----\n?")


class SiteError(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise SiteError(message)


def json_bytes(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode()


def unique_object(items):
    result = {}
    for key, value in items:
        require(key not in result, "duplicate JSON field")
        result[key] = value
    return result


def parse_json(raw):
    return json.loads(raw, object_pairs_hook=unique_object)


def bounded_read(file, limit):
    raw = file.read(limit + 1)
    require(len(raw) <= limit, "input exceeds size limit")
    return raw


def read_path(path, limit):
    with path.open("rb") as file:
        return bounded_read(file, limit)


def atomic_write(path, raw):
    descriptor, temporary = tempfile.mkstemp(prefix=".write-", dir=path.parent)
    try:
        with os.fdopen(descriptor, "wb") as file:
            file.write(raw)
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, path)
        directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        Path(temporary).unlink(missing_ok=True)


def private_file(path, flags=os.O_RDONLY):
    descriptor = os.open(path, flags | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600)
    mode = os.fstat(descriptor)
    if not stat.S_ISREG(mode.st_mode) or mode.st_uid != os.getuid() or stat.S_IMODE(mode.st_mode) != 0o600:
        os.close(descriptor)
        raise SiteError("private state permissions must be 0600 and owned by the service user")
    return descriptor


@contextmanager
def locked_state(directory, create=False):
    if create:
        directory.mkdir(mode=0o700, exist_ok=True)
    mode = directory.lstat()
    require(stat.S_ISDIR(mode.st_mode) and mode.st_uid == os.getuid()
            and stat.S_IMODE(mode.st_mode) == 0o700,
            "private state directory permissions must be 0700 and owned by the service user")
    lock = private_file(directory / ".lock", os.O_RDWR | os.O_CREAT)
    try:
        fcntl.flock(lock, fcntl.LOCK_EX)
        yield directory / "state.json"
    finally:
        os.close(lock)


def read_state(path):
    with os.fdopen(private_file(path), "rb") as file:
        return parse_json(bounded_read(file, MAX_STATE_BYTES))


def save_state(path, state):
    raw = json_bytes(state) + b"\n"
    require(len(raw) <= MAX_STATE_BYTES, "state exceeds size limit")
    atomic_write(path, raw)


def openssl(*args, data=None, error="OpenSSL operation failed"):
    result = subprocess.run(
        ["openssl", *args], input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        timeout=8, check=False,
    )
    require(result.returncode == 0, error)
    return result.stdout


def public_key(certificate):
    require(isinstance(certificate, str) and len(certificate) <= 8192
            and PEM.fullmatch(certificate), "invalid public certificate")
    return openssl("x509", "-pubkey", "-noout", data=certificate.encode(), error="invalid public certificate")


def fingerprint(key, agent=False):
    der = openssl("pkey", "-pubin", "-outform", "DER", data=key)
    if agent:
        require(len(der) == len(P256_SPKI_HEADER) + 64 and der.startswith(P256_SPKI_HEADER),
                "agent certificate requires a P-256 key")
    return hashlib.sha256(der).hexdigest()


def validate_endpoint(endpoint, data=False):
    fields = {"ip", "port", "certificate"}
    if data:
        fields |= {"tls_name", "data_port_base"}
    require(isinstance(endpoint, dict) and set(endpoint) == fields, "invalid endpoint fields")
    require(isinstance(endpoint["ip"], str), "IPv4 endpoint is required")
    address = ipaddress.IPv4Address(endpoint["ip"])
    require(not address.is_unspecified and not address.is_multicast and str(address) != "255.255.255.255",
            "endpoint must be a connectable IPv4 address")
    port = endpoint["port"]
    require(type(port) is int and 1 <= port <= 65535, "invalid endpoint port")
    if data:
        name = endpoint["tls_name"]
        require(isinstance(name, str) and TLS_NAME.fullmatch(name), "invalid TLS service name")
        base = endpoint["data_port_base"]
        require(type(base) is int and 1 <= base <= 65536 - PASSIVE_WINDOW, "invalid passive port range")
        require(not base <= port < base + PASSIVE_WINDOW, "control port overlaps passive port range")


def validate_card(card):
    fields = {"schema", "site_id", "node_id", "name", "version", "issued_at", "expires_at", "agent", "v3"}
    require(isinstance(card, dict) and set(card) == fields, "invalid card fields")
    require(card["schema"] == "cpnetflux.site-card.v1", "unsupported card schema")
    for field, pattern in (("site_id", SITE_ID), ("node_id", SITE_ID), ("name", NAME)):
        require(isinstance(card[field], str) and pattern.fullmatch(card[field]), f"invalid {field}")
    require(type(card["version"]) is int and 1 <= card["version"] <= 2**31 - 1, "invalid card version")
    issued, expires = card["issued_at"], card["expires_at"]
    require(type(issued) is int and type(expires) is int
            and 0 < expires - issued <= CARD_LIFETIME, "invalid card validity period")
    now = int(time.time())
    require(expires > now, "card is expired")
    require(issued <= now + 300, "card is not yet valid")
    validate_endpoint(card["agent"])
    validate_endpoint(card["v3"], data=True)
    agent, v3 = card["agent"], card["v3"]
    require(agent["ip"] != v3["ip"] or (agent["port"] != v3["port"]
            and not v3["data_port_base"] <= agent["port"] < v3["data_port_base"] + PASSIVE_WINDOW),
            "agent port overlaps V3 ports")


def verify_certificate(certificate, purpose, name=None):
    # Verify the pinned leaf itself. Site identity and host binding are checked separately.
    args = ["verify", "-partial_chain", "-purpose", purpose, "-trusted", "/dev/stdin"]
    if name:
        try:
            ipaddress.ip_address(name)
        except ValueError:
            args.extend(("-verify_hostname", name))
        else:
            args.extend(("-verify_ip", name))
    with tempfile.NamedTemporaryFile() as leaf:
        leaf.write(certificate.encode())
        leaf.flush()
        openssl(*args, leaf.name, data=certificate.encode(), error="invalid or expired TLS certificate")


def verify_card(path, expected):
    require(FINGERPRINT.fullmatch(expected) is not None, "expected a 64-digit SHA-256 fingerprint")
    envelope = parse_json(read_path(path, MAX_CARD_BYTES))
    require(isinstance(envelope, dict) and set(envelope) == {"card", "signature"}, "invalid card envelope")
    card, signature_text = envelope["card"], envelope["signature"]
    validate_card(card)
    key = public_key(card["agent"]["certificate"])
    require(hmac.compare_digest(fingerprint(key, agent=True), expected), "agent fingerprint mismatch")
    require(isinstance(signature_text, str) and len(signature_text) <= 256, "invalid card signature")
    try:
        signature = base64.b64decode(signature_text, validate=True)
    except ValueError as error:
        raise SiteError("invalid card signature") from error
    with tempfile.NamedTemporaryFile() as key_file, tempfile.NamedTemporaryFile() as signature_file:
        key_file.write(key)
        key_file.flush()
        signature_file.write(signature)
        signature_file.flush()
        openssl("dgst", "-sha256", "-verify", key_file.name, "-signature", signature_file.name,
                data=json_bytes(card), error="invalid card signature")
    agent = card["agent"]
    verify_certificate(agent["certificate"], "sslserver", agent["ip"])
    verify_certificate(agent["certificate"], "sslclient")
    v3 = card["v3"]
    v3_fingerprint = fingerprint(public_key(v3["certificate"]))
    require(v3_fingerprint != expected, "agent and V3 identities must use independent keys")
    verify_certificate(v3["certificate"], "sslserver", v3["tls_name"])
    verify_certificate(v3["certificate"], "sslclient")
    return card, v3_fingerprint


def initialize(args, path):
    require(not path.exists(), "site is already initialized")
    issued = int(time.time())
    site_id, node_id = uuid.uuid4().hex, uuid.uuid4().hex
    agent_ip = str(ipaddress.IPv4Address(args.agent_ip))
    v3_certificate = read_path(args.v3_certificate, 8192).decode()
    public_key(v3_certificate)
    verify_certificate(v3_certificate, "sslserver", args.tls_name)
    verify_certificate(v3_certificate, "sslclient")
    # Prepare the whole identity before publishing state.json. An interrupted init can retry.
    with tempfile.TemporaryDirectory(dir=path.parent) as temp:
        key_path, cert_path = Path(temp) / "agent.key", Path(temp) / "agent.crt"
        openssl("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                "-noenc", "-days", "365", "-subj", f"/CN={site_id}",
                "-addext", f"subjectAltName=IP:{agent_ip}", "-addext", "basicConstraints=critical,CA:FALSE",
                "-addext", "keyUsage=critical,digitalSignature",
                "-addext", "extendedKeyUsage=serverAuth,clientAuth",
                "-keyout", key_path, "-out", cert_path)
        certificate = cert_path.read_text()
        card = {
            "schema": "cpnetflux.site-card.v1", "site_id": site_id, "node_id": node_id,
            "name": args.name, "version": 1, "issued_at": issued, "expires_at": issued + CARD_LIFETIME,
            "agent": {"ip": agent_ip, "port": args.agent_port, "certificate": certificate},
            "v3": {"ip": args.v3_ip, "port": args.v3_port, "tls_name": args.tls_name,
                   "data_port_base": args.data_port_base, "certificate": v3_certificate},
        }
        validate_card(card)
        identity = fingerprint(public_key(certificate), agent=True)
        atomic_write(path.parent / "agent.key", read_path(key_path, 8192))
        atomic_write(path.parent / "agent.crt", certificate.encode())
        save_state(path, {"card": card, "fingerprint": identity, "peers": {}})
    return {"site_id": site_id, "node_id": node_id, "fingerprint": identity}


def export_card(args, path, state):
    card = state["card"]
    validate_card(card)
    key = path.parent / "agent.key"
    os.close(private_file(key))
    signature = openssl("dgst", "-sha256", "-sign", key, data=json_bytes(card))
    envelope = {"card": card, "signature": base64.b64encode(signature).decode()}
    # Exclusive output protects pre-existing operator files.
    with args.output.open("xb") as output:
        output.write(json_bytes(envelope) + b"\n")
    return {"site_id": card["site_id"], "version": card["version"], "fingerprint": state["fingerprint"]}


def import_card(args, path, state):
    card, v3_fingerprint = verify_card(args.card, args.fingerprint.lower())
    own = state["card"]
    require(card["site_id"] != own["site_id"] and card["node_id"] != own["node_id"]
            and args.fingerprint.lower() != state["fingerprint"], "cannot import own identity")
    peers = state["peers"]
    site_id = card["site_id"]
    previous = peers.get(site_id)
    if previous:
        old_card = previous["card"]
        require(old_card["node_id"] == card["node_id"]
                and previous["fingerprint"] == args.fingerprint.lower(), "peer identity replacement requires approval")
        require(card["version"] >= old_card["version"], "card has an older version")
        if card["version"] == old_card["version"]:
            require(card == old_card, "different card with the same version")
            return {"site_id": site_id, "status": "unchanged"}
        require(previous["v3_fingerprint"] == v3_fingerprint,
                "V3 key replacement requires approval")
        peer = {**previous, "card": card, "v3_fingerprint": v3_fingerprint}
        if peer["status"] != "revoked":
            peer["status"] = "imported"
    else:
        require(len(peers) < PEER_LIMIT, "site has reached its peer limit")
        require(all(peer["card"]["node_id"] != card["node_id"]
                    and peer["fingerprint"] != args.fingerprint.lower() for peer in peers.values()),
                "node or agent key is already bound to a site")
        peer = {"card": card, "fingerprint": args.fingerprint.lower(),
                "v3_fingerprint": v3_fingerprint, "status": "imported"}
    peers[site_id] = peer
    save_state(path, state)
    return {"site_id": site_id, "status": "imported"}


def list_peers(state):
    return {"peers": [
        {"site_id": site_id, "node_id": peer["card"]["node_id"], "name": peer["card"]["name"],
         "version": peer["card"]["version"], "fingerprint": peer["fingerprint"],
         "v3_fingerprint": peer["v3_fingerprint"], "status": peer["status"],
         "grants": list(peer.get("grants", {}).values())}
        for site_id, peer in sorted(state["peers"].items())
    ]}


def active_peer(state, site_id):
    peer = state["peers"].get(site_id)
    require(peer is not None, "unknown peer")
    require(peer["status"] != "revoked", "peer is revoked")
    require(peer["card"]["expires_at"] > int(time.time()), "peer card is expired")
    return peer


def grant_access(args, path, state):
    peer = active_peer(state, args.site_id)
    require(peer["status"] == "confirmed", "peer confirmation is required")
    require(NAME.fullmatch(args.alias), "invalid directory alias")
    require(args.root.is_absolute(), "grant root must be absolute")
    root = args.root.resolve(strict=True)
    require(root.is_dir(), "grant root must be a directory")
    require(0 < args.valid_for <= CARD_LIFETIME, "grant lifetime must be within 30 days")
    require(args.direction == "upload" or not args.overwrite, "overwrite is upload-only")
    grant = {
        "direction": args.direction, "alias": args.alias, "root": str(root),
        "overwrite": args.overwrite, "expires_at": int(time.time()) + args.valid_for,
    }
    grants = peer.setdefault("grants", {})
    grants[f"{args.direction}:{args.alias}"] = grant
    save_state(path, state)
    return {"status": "granted", "direction": args.direction, "alias": args.alias}


def revoke_peer(args, path, state):
    peer = state["peers"].get(args.site_id)
    require(peer is not None, "unknown peer")
    peer.update(status="revoked", grants={})
    save_state(path, state)
    return {"status": "revoked", "site_id": args.site_id}


def tls_context(directory, certificates, server=False):
    purpose = ssl.Purpose.CLIENT_AUTH if server else ssl.Purpose.SERVER_AUTH
    context = ssl.create_default_context(purpose, cadata="".join(certificates))
    if not server:
        context.check_hostname = True
    context.verify_mode = ssl.CERT_REQUIRED
    context.verify_flags |= ssl.VERIFY_X509_PARTIAL_CHAIN
    context.minimum_version = ssl.TLSVersion.TLSv1_3
    key = directory / "agent.key"
    os.close(private_file(key))
    context.load_cert_chain(directory / "agent.crt", key)
    return context


def confirmation_message(card):
    return {field: card[field] for field in ("site_id", "node_id", "version")}


def send_confirmation(connection, card):
    connection.sendall(json_bytes(confirmation_message(card)) + b"\n")


def receive_confirmation(connection):
    data = bytearray()
    deadline = time.monotonic() + 3
    while len(data) < 512:
        remaining = deadline - time.monotonic()
        require(remaining > 0, "confirmation deadline exceeded")
        connection.settimeout(remaining)
        chunk = connection.recv(512 - len(data))
        require(chunk, "incomplete confirmation")
        data.extend(chunk)
        if data.endswith(b"\n"):
            message = parse_json(data)
            require(isinstance(message, dict) and set(message) == {"site_id", "node_id", "version"}
                    and isinstance(message["site_id"], str) and type(message["version"]) is int,
                    "invalid confirmation")
            return message
    raise SiteError("confirmation exceeds size limit")


def confirm_identity(path, state, message, presented_certificate):
    site_id = message["site_id"]
    peer = active_peer(state, site_id)
    card = peer["card"]
    expected = ssl.PEM_cert_to_DER_cert(card["agent"]["certificate"])
    require(hmac.compare_digest(expected, presented_certificate), "agent certificate mismatch")
    require(message == confirmation_message(card), "agent card version or node identity mismatch")
    if peer["status"] != "confirmed":
        peer["status"] = "confirmed"
        save_state(path, state)
    return {"status": "confirmed", "site_id": site_id}


def confirm_peer(args):
    directory = args.state_dir
    with locked_state(directory) as path:
        state = read_state(path)
        own = state["card"]
        validate_card(own)
        agent = active_peer(state, args.site_id)["card"]["agent"]
    endpoint = (agent["ip"], agent["port"])
    context = tls_context(directory, [agent["certificate"]])
    try:
        with socket.create_connection(endpoint, timeout=3) as stream:
            with context.wrap_socket(stream, server_hostname=agent["ip"]) as connection:
                send_confirmation(connection, own)
                message = receive_confirmation(connection)
                require(message["site_id"] == args.site_id, "unexpected site identity")
                certificate = connection.getpeercert(binary_form=True)
                with locked_state(directory) as path:
                    return confirm_identity(path, read_state(path), message, certificate)
    except (OSError, ValueError, RecursionError) as error:
        raise SiteError("agent TLS confirmation failed") from error


def serve(args):
    directory = args.state_dir
    with locked_state(directory) as path:
        endpoint = read_state(path)["card"]["agent"]
    with socket.create_server((endpoint["ip"], endpoint["port"]), backlog=16) as listener:
        while True:
            stream, _ = listener.accept()
            with stream:
                stream.settimeout(3)
                try:
                    with locked_state(directory) as path:
                        state = read_state(path)
                        certificates = [
                            peer["card"]["agent"]["certificate"] for peer in state["peers"].values()
                            if peer["status"] != "revoked" and peer["card"]["expires_at"] > int(time.time())
                        ]
                    require(certificates, "no active peers")
                    context = tls_context(directory, certificates, server=True)
                    with context.wrap_socket(stream, server_side=True) as connection:
                        message = receive_confirmation(connection)
                        certificate = connection.getpeercert(binary_form=True)
                        with locked_state(directory) as path:
                            state = read_state(path)
                            validate_card(state["card"])
                            confirm_identity(path, state, message, certificate)
                        send_confirmation(connection, state["card"])
                except (OSError, ValueError, RecursionError):
                    # Each socket is independent. The client receives only a closed connection.
                    continue


def parser():
    command = argparse.ArgumentParser(prog="cpnetflux-site", description=__doc__)
    command.add_argument("--state-dir", type=Path, required=True)
    commands = command.add_subparsers(dest="action", required=True)
    init = commands.add_parser("init")
    for name in ("name", "agent-ip", "v3-ip", "tls-name"):
        init.add_argument(f"--{name}", required=True)
    for name in ("agent-port", "v3-port", "data-port-base"):
        init.add_argument(f"--{name}", type=int, required=True)
    init.add_argument("--v3-certificate", type=Path, required=True)
    commands.add_parser("export-card").add_argument("output", type=Path)
    load = commands.add_parser("import-card")
    load.add_argument("card", type=Path)
    load.add_argument("--fingerprint", required=True)
    commands.add_parser("list-peers")
    commands.add_parser("serve")
    commands.add_parser("confirm-peer").add_argument("site_id")
    commands.add_parser("revoke-peer").add_argument("site_id")
    grant = commands.add_parser("grant")
    grant.add_argument("site_id")
    grant.add_argument("--direction", choices=("upload", "download"), required=True)
    grant.add_argument("--alias", required=True)
    grant.add_argument("--root", type=Path, required=True)
    grant.add_argument("--valid-for", type=int, required=True)
    grant.add_argument("--overwrite", action="store_true")
    return command


def main():
    args = parser().parse_args()
    try:
        if args.action == "serve":
            serve(args)
            return 0
        if args.action == "confirm-peer":
            print(json.dumps(confirm_peer(args)))
            return 0
        with locked_state(args.state_dir, create=args.action == "init") as path:
            if args.action == "init":
                result = initialize(args, path)
            else:
                state = read_state(path)
                if args.action == "export-card":
                    result = export_card(args, path, state)
                elif args.action == "import-card":
                    result = import_card(args, path, state)
                elif args.action == "grant":
                    result = grant_access(args, path, state)
                elif args.action == "revoke-peer":
                    result = revoke_peer(args, path, state)
                else:
                    result = list_peers(state)
        print(json.dumps(result))
    except (OSError, ValueError, RecursionError, subprocess.SubprocessError) as error:
        print(f"cpnetflux-site: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
