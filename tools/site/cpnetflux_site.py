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


def policy_bytes(state):
    header = "CPNETFLUX_SITE_POLICY 1"
    records = [header]
    for peer in state["peers"].values():
        if peer["status"] != "confirmed":
            continue
        pin = peer["v3_fingerprint"]
        expires = min(state["card"]["expires_at"], peer["card"]["expires_at"])
        records.append(f"peer {pin} {expires}")
        for grant in peer.get("grants", {}).values():
            # Reissue pre-existing grants explicitly before allowing them onto the wire.
            if "revision" not in grant:
                continue
            root = grant["root"].replace("\\", "\\\\").replace('"', '\\"')
            records.append(f'grant {pin} {min(expires, grant["expires_at"])} {grant["direction"]} '
                           f'{grant["alias"]} {grant["revision"]} {int(grant["overwrite"])} "{root}"')
    raw = ("\n".join(records) + "\n").encode()
    require(len(raw) <= 1024 * 1024, "V3 policy exceeds size limit")
    return raw


def save_state(path, state):
    raw = json_bytes(state) + b"\n"
    require(len(raw) <= MAX_STATE_BYTES, "state exceeds size limit")
    projection = path.parent / "v3-policy"
    policy = policy_bytes(state)
    # Invalidate the old projection before persisting state. An interrupted update fails closed.
    # Publish the new projection only after the state containing its grants is durable.
    atomic_write(projection, b"CPNETFLUX_SITE_POLICY 1\n")
    atomic_write(path, raw)
    atomic_write(projection, policy)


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


def issue_agent_certificate(site_id, address, key_args):
    return openssl(
        "req", "-x509", *key_args, "-days", "365", "-subj", f"/CN={site_id}",
        "-addext", f"subjectAltName=IP:{address}", "-addext", "basicConstraints=critical,CA:FALSE",
        "-addext", "keyUsage=critical,digitalSignature",
        "-addext", "extendedKeyUsage=serverAuth,clientAuth",
        error="cannot issue site agent certificate",
    ).decode()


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
        key_path = Path(temp) / "agent.key"
        certificate = issue_agent_certificate(
            site_id, agent_ip, ("-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                                "-noenc", "-keyout", key_path),
        )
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
        save_state(path, {"card": card, "fingerprint": identity, "peers": {}})
    return {"site_id": site_id, "node_id": node_id, "fingerprint": identity}


def agent_key_path(directory, state):
    name = state.get("agent_key", "agent.key")
    require(name in ("agent.key", f'agent-{state["fingerprint"]}.key'), "invalid agent key reference")
    return directory / name


def export_card(args, path, state):
    card = state["card"]
    validate_card(card)
    key = agent_key_path(path.parent, state)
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
    own_v3_pin = fingerprint(public_key(own["v3"]["certificate"]))
    require(v3_fingerprint != own_v3_pin, "cannot import own V3 identity")
    peers = state["peers"]
    site_id = card["site_id"]
    previous = peers.get(site_id)
    if previous:
        require(previous["status"] != "revoked", "peer is revoked; use repair-peer after verification")
        old_card = previous["card"]
        require(old_card["node_id"] == card["node_id"]
                and previous["fingerprint"] == args.fingerprint.lower(), "peer identity replacement requires approval")
        require(card["version"] >= old_card["version"], "card has an older version")
        if card["version"] == old_card["version"]:
            require(card == old_card, "different card with the same version")
            return {"site_id": site_id, "status": "unchanged"}
        require(previous["v3_fingerprint"] == v3_fingerprint,
                "V3 key replacement requires approval")
        peer = {**previous, "card": card, "v3_fingerprint": v3_fingerprint, "status": "imported"}
    else:
        require(len(peers) < PEER_LIMIT, "site has reached its peer limit")
        require(all(peer["card"]["node_id"] != card["node_id"]
                    and peer["fingerprint"] != args.fingerprint.lower()
                    and peer["v3_fingerprint"] != v3_fingerprint for peer in peers.values()),
                "node or agent key is already bound to a site")
        peer = {"card": card, "fingerprint": args.fingerprint.lower(),
                "v3_fingerprint": v3_fingerprint, "status": "imported"}
    peers[site_id] = peer
    save_state(path, state)
    return {"site_id": site_id, "status": "imported"}


def repair_peer(args, path, state):
    peers = state["peers"]
    previous = peers.get(args.site_id)
    require(previous is not None, "unknown peer")
    require(previous["status"] == "revoked", "revoke the peer first")
    agent_pin = args.fingerprint.lower()
    card, v3_pin = verify_card(args.card, agent_pin)
    expected_v3_pin = args.v3_fingerprint.lower()
    require(FINGERPRINT.fullmatch(expected_v3_pin), "expected a 64-digit V3 SHA-256 fingerprint")
    require(hmac.compare_digest(v3_pin, expected_v3_pin), "V3 fingerprint mismatch")
    require(card["site_id"] == args.site_id, "site identity mismatch")
    require(card["node_id"] == previous["card"]["node_id"], "node identity mismatch")
    require(card["version"] > previous["card"]["version"], "repair requires a newer card version")
    pins = {agent_pin, v3_pin}
    own_v3_pin = fingerprint(public_key(state["card"]["v3"]["certificate"]))
    require(pins.isdisjoint({state["fingerprint"], own_v3_pin}), "cannot import own identity")
    require(all(pins.isdisjoint({peer["fingerprint"], peer["v3_fingerprint"]})
                for site, peer in peers.items() if site != args.site_id), "key is already bound to a site")
    peers[args.site_id] = {"card": card, "fingerprint": agent_pin, "v3_fingerprint": v3_pin,
                          "status": "imported", "grants": {}}
    save_state(path, state)
    return {"site_id": args.site_id, "status": "imported", "version": card["version"]}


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
    require(all(ord(char) >= 32 and ord(char) != 127 for char in str(root)),
            "grant root contains a control character")
    require(args.direction == "upload" or not args.overwrite, "overwrite is upload-only")
    grant = {
        "direction": args.direction, "alias": args.alias, "root": str(root),
        "overwrite": args.overwrite, "expires_at": int(time.time()) + args.valid_for,
        "revision": uuid.uuid4().hex,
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


def advance_card_version(card):
    now = int(time.time())
    require(card["version"] < 2**31 - 1, "card version exhausted")
    card["version"] += 1
    card["issued_at"], card["expires_at"] = now, now + CARD_LIFETIME


def renew_card(args, path, state):
    card = state["card"]
    advance_card_version(card)
    agent, v3 = card["agent"], card["v3"]
    if args.agent_port is not None:
        agent["port"] = args.agent_port
    if args.agent_ip is not None:
        agent["ip"] = str(ipaddress.IPv4Address(args.agent_ip))
    for attr, field in (("v3_ip", "ip"), ("v3_port", "port"), ("data_port_base", "data_port_base")):
        if getattr(args, attr) is not None:
            v3[field] = getattr(args, attr)
    validate_card(card)
    if args.refresh_agent_cert or args.agent_ip is not None:
        key = agent_key_path(path.parent, state)
        os.close(private_file(key))
        certificate = issue_agent_certificate(card["site_id"], agent["ip"], ("-new", "-key", key))
        require(hmac.compare_digest(fingerprint(public_key(certificate), agent=True), state["fingerprint"]),
                "agent key does not match the site identity")
        agent["certificate"] = certificate
    if args.v3_certificate is not None:
        certificate = read_path(args.v3_certificate, 8192).decode()
        require(hmac.compare_digest(fingerprint(public_key(certificate)),
                                    fingerprint(public_key(v3["certificate"]))),
                "renewal requires the same V3 public key")
        v3["certificate"] = certificate
    verify_certificate(agent["certificate"], "sslserver", agent["ip"])
    verify_certificate(agent["certificate"], "sslclient")
    verify_certificate(v3["certificate"], "sslserver", v3["tls_name"])
    verify_certificate(v3["certificate"], "sslclient")
    save_state(path, state)
    return {"site_id": card["site_id"], "version": card["version"]}


def rotate_keys(args, path, state):
    require((args.v3_certificate is None) == (args.v3_key is None),
            "provide both the new V3 certificate and key")
    require(args.agent or args.v3_key is not None, "select at least one key to rotate")
    card = state["card"]
    advance_card_version(card)
    agent, v3 = card["agent"], card["v3"]
    v3_pin = fingerprint(public_key(v3["certificate"]))
    if args.v3_key is not None:
        certificate = read_path(args.v3_certificate, 8192).decode()
        new_pin = fingerprint(public_key(certificate))
        require(new_pin == private_key_fingerprint(args.v3_key), "V3 key does not match the certificate")
        require(new_pin != v3_pin, "V3 public key is unchanged; use renew-card")
        v3["certificate"], v3_pin = certificate, new_pin
    verify_certificate(v3["certificate"], "sslserver", v3["tls_name"])
    verify_certificate(v3["certificate"], "sslclient")
    previous_agent_key = None
    with tempfile.TemporaryDirectory(dir=path.parent) as temporary:
        agent_pin = state["fingerprint"]
        key_path = Path(temporary) / "agent.key"
        if args.agent:
            agent["certificate"] = issue_agent_certificate(
                card["site_id"], agent["ip"], ("-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                                               "-noenc", "-keyout", key_path),
            )
            agent_pin = fingerprint(public_key(agent["certificate"]), agent=True)
        verify_certificate(agent["certificate"], "sslserver", agent["ip"])
        verify_certificate(agent["certificate"], "sslclient")
        validate_card(card)
        require(agent_pin != v3_pin, "agent and V3 identities must use independent keys")
        require(all({agent_pin, v3_pin}.isdisjoint({peer["fingerprint"], peer["v3_fingerprint"]})
                    for peer in state["peers"].values()), "key is already bound to a site")
        if args.agent:
            previous_agent_key = agent_key_path(path.parent, state).name
            key_name = f"agent-{agent_pin}.key"
            atomic_write(path.parent / key_name, read_path(key_path, 8192))
            state.update(fingerprint=agent_pin, agent_key=key_name)
        for peer in state["peers"].values():
            if peer["status"] != "revoked":
                peer.update(status="imported", grants={})
        save_state(path, state)
    result = {"site_id": card["site_id"], "version": card["version"],
              "fingerprint": agent_pin, "v3_fingerprint": v3_pin}
    if previous_agent_key is not None:
        result["previous_agent_key"] = previous_agent_key
    return result


def peer_profile(state, site_id):
    validate_card(state["card"])
    peer = active_peer(state, site_id)
    require(peer["status"] == "confirmed", "peer confirmation is required")
    v3 = peer["card"]["v3"]
    return {"site_id": site_id, "node_id": peer["card"]["node_id"], "card_version": peer["card"]["version"],
            "local_bind": state["card"]["v3"]["ip"], "peer_ip": v3["ip"], "control_port": v3["port"],
            "tls_name": v3["tls_name"], "peer_spki_sha256": peer["v3_fingerprint"],
            "data_port_base": v3["data_port_base"], "data_port_last": v3["data_port_base"] + PASSIVE_WINDOW - 1}


def private_key_fingerprint(key):
    os.close(private_file(key))
    return fingerprint(openssl("pkey", "-in", key, "-passin", "pass:", "-pubout",
                               error="cannot read V3 private key"))


def runtime_command(args, path, state):
    card = state["card"]
    validate_card(card)
    local = card["v3"]
    key = args.v3_key.resolve(strict=True)
    require(private_key_fingerprint(key) == fingerprint(public_key(local["certificate"])),
            "local V3 key does not match the site card")
    leaf = path.parent / "local-v3.pem"
    atomic_write(leaf, local["certificate"].encode())
    if args.action == "start-v3":
        peers = [peer["card"]["v3"]["certificate"] for peer in state["peers"].values()
                 if peer["status"] == "confirmed" and peer["card"]["expires_at"] > int(time.time())]
        require(peers, "confirm at least one peer before starting V3")
        trust = path.parent / "trusted-v3-peers.pem"
        atomic_write(trust, ("\n".join(peers) + "\n").encode())
        save_state(path, state)
        root = args.root.resolve(strict=True)
        require(root.is_dir(), "V3 root must be a directory")
        command = [str(args.bin_dir / "cpnetflux-gridftp-server"), "--host", local["ip"],
                   "--port", str(local["port"]), "--data-port-base", str(local["data_port_base"]),
                   "--root", str(root), "--tls-client-auth", "required",
                   "--site-policy", str(path.parent / "v3-policy")]
        if args.site_lanes == 4:
            command.extend(("--site-max-lanes", "4"))
    else:
        profile = peer_profile(state, args.site_id)
        require(NAME.fullmatch(args.alias), "invalid directory alias")
        peer = state["peers"][args.site_id]
        trust = path.parent / f'peer-{args.site_id}-v{profile["card_version"]}.pem'
        atomic_write(trust, peer["card"]["v3"]["certificate"].encode())
        upload = args.direction == "upload"
        binary = "cpnetflux-tree-upload-client" if upload else "cpnetflux-tree-download-client"
        local_dir = str(args.local_dir.absolute())
        command = [str(args.bin_dir / binary), "--host", profile["peer_ip"],
                   "--local-bind-address", profile["local_bind"], "--port", str(profile["control_port"]),
                   "--tls-server-name", profile["tls_name"], "--tls-peer-spki-sha256", profile["peer_spki_sha256"],
                   "--site-managed", "on", "--site-data-port-base", str(profile["data_port_base"]),
                   "--source-dir", local_dir if upload else args.alias, "--dest-dir", args.alias if upload else local_dir,
                   "--transfer-timeout-ms", str(args.timeout_ms)]
        if args.json_summary is not None:
            command.extend(("--json-summary", str(args.json_summary.absolute())))
        if args.site_lanes == 4:
            command.extend(("--connections", "4", "--file-parallelism", "4", "--control-reuse", "worker",
                            "--data-session-reuse", "tree", "--file-scheduling", "dynamic",
                            "--reconnect-attempts", "2"))
        if args.resume:
            command.append("--resume")
    return command + ["--tls-mode", "required", "--data-tls-mode", "required", "--data-transport", "tcp",
                      "--tls-ca-file", str(trust), "--tls-cert-file", str(leaf), "--tls-key-file", str(key)]


def tls_context(key, own_certificate, trusted_peers, server=False):
    purpose = ssl.Purpose.CLIENT_AUTH if server else ssl.Purpose.SERVER_AUTH
    context = ssl.create_default_context(purpose, cadata="".join(trusted_peers))
    if not server:
        context.check_hostname = True
    context.verify_mode = ssl.CERT_REQUIRED
    context.verify_flags |= ssl.VERIFY_X509_PARTIAL_CHAIN
    context.minimum_version = ssl.TLSVersion.TLSv1_3
    os.close(private_file(key))
    # Load the leaf from the same state snapshot as the announced card version.
    with tempfile.NamedTemporaryFile() as leaf:
        leaf.write(own_certificate.encode())
        leaf.flush()
        context.load_cert_chain(leaf.name, key)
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
    context = tls_context(agent_key_path(directory, state), own["agent"]["certificate"], [agent["certificate"]])
    try:
        with socket.create_connection(endpoint, timeout=3) as stream:
            with context.wrap_socket(stream, server_hostname=agent["ip"]) as connection:
                send_confirmation(connection, own)
                message = receive_confirmation(connection)
                require(message["site_id"] == args.site_id, "unexpected site identity")
                certificate = connection.getpeercert(binary_form=True)
                with locked_state(directory) as path:
                    state = read_state(path)
                    require(state["card"] == own, "local card changed during confirmation")
                    return confirm_identity(path, state, message, certificate)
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
                        own = state["card"]
                        validate_card(own)
                        agent = own["agent"]
                        require((agent["ip"], agent["port"]) == listener.getsockname(),
                                "restart agent after a listener address change")
                        certificates = [
                            peer["card"]["agent"]["certificate"] for peer in state["peers"].values()
                            if peer["status"] != "revoked" and peer["card"]["expires_at"] > int(time.time())
                        ]
                    require(certificates, "no active peers")
                    context = tls_context(agent_key_path(directory, state), agent["certificate"],
                                          certificates, server=True)
                    with context.wrap_socket(stream, server_side=True) as connection:
                        message = receive_confirmation(connection)
                        certificate = connection.getpeercert(binary_form=True)
                        with locked_state(directory) as path:
                            state = read_state(path)
                            require(state["card"] == own, "local card changed during confirmation")
                            confirm_identity(path, state, message, certificate)
                        send_confirmation(connection, own)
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
    repair = commands.add_parser("repair-peer")
    repair.add_argument("site_id")
    repair.add_argument("card", type=Path)
    repair.add_argument("--fingerprint", required=True)
    repair.add_argument("--v3-fingerprint", required=True)
    rotate = commands.add_parser("rotate-keys")
    rotate.add_argument("--agent", action="store_true")
    rotate.add_argument("--v3-certificate", type=Path)
    rotate.add_argument("--v3-key", type=Path)
    commands.add_parser("list-peers")
    commands.add_parser("serve")
    renew = commands.add_parser("renew-card")
    renew.add_argument("--agent-ip")
    renew.add_argument("--agent-port", type=int)
    renew.add_argument("--refresh-agent-cert", action="store_true")
    renew.add_argument("--v3-certificate", type=Path)
    renew.add_argument("--v3-ip")
    renew.add_argument("--v3-port", type=int)
    renew.add_argument("--data-port-base", type=int)
    commands.add_parser("resolve-peer").add_argument("site_id")
    start = commands.add_parser("start-v3")
    start.add_argument("--root", type=Path, required=True)
    transfer = commands.add_parser("transfer")
    transfer.add_argument("site_id")
    transfer.add_argument("--direction", choices=("upload", "download"), required=True)
    transfer.add_argument("--alias", required=True)
    transfer.add_argument("--local-dir", type=Path, required=True)
    transfer.add_argument("--timeout-ms", type=int, default=300000)
    transfer.add_argument("--resume", action="store_true")
    transfer.add_argument("--json-summary", type=Path)
    for operation in (start, transfer):
        operation.add_argument("--site-lanes", type=int, choices=(1, 4), default=1)
        operation.add_argument("--bin-dir", type=Path, required=True)
        operation.add_argument("--v3-key", type=Path, required=True)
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
    command = None
    try:
        args.state_dir = args.state_dir.absolute()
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
                elif args.action == "repair-peer":
                    result = repair_peer(args, path, state)
                elif args.action == "rotate-keys":
                    result = rotate_keys(args, path, state)
                elif args.action == "renew-card":
                    result = renew_card(args, path, state)
                elif args.action == "resolve-peer":
                    result = peer_profile(state, args.site_id)
                elif args.action in {"start-v3", "transfer"}:
                    command = runtime_command(args, path, state)
                elif args.action == "grant":
                    result = grant_access(args, path, state)
                elif args.action == "revoke-peer":
                    result = revoke_peer(args, path, state)
                else:
                    result = list_peers(state)
        if command:
            os.execv(command[0], command)
        print(json.dumps(result))
    except (OSError, ValueError, RecursionError, subprocess.SubprocessError) as error:
        print(f"cpnetflux-site: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
