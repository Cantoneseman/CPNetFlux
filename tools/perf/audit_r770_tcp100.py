#!/usr/bin/env python3
"""Check the two selected R770 TCP100 series on the local evidence host."""
import argparse
import json
import re
from pathlib import Path
from statistics import median

REVISION = "eee680eaac1e31e4f863b4fb3f2e8351491fb327"
DIGEST = "9c31137293d4aa157e7edea5c763aaf5952ef97db700979b3cf68e3471a25052"
SIZE = 8 * 1024**3
ERRORS = ("rx_out_of_buffer", "rx_discards_phy", "tx_discards_phy",
          "rx_crc_errors_phy", "tx_errors_phy")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def counters(path, local, peer):
    raw = path.read_text()
    require(f"{peer} from {local} dev eno17095np0" in raw, f"route in {path}")
    values = {k: int(v) for k, v in re.findall(r"^\s+(\w+): (\d+)", raw, re.M)}
    header, data = re.findall(r"^Tcp: .*", raw, re.M)
    values["retrans"] = int(data.split()[header.split().index("RetransSegs")])
    return values


def audit(root, host, tag, source, lanes, rate):
    def path(suffix):
        return root / (tag + suffix)

    local, peer = (f"192.168.100.{n}" for n in (host, 3-host))
    sender = host == source
    require(path(".rev").read_text().strip() == REVISION, "revision")
    require("huge=within_size" in path(".mount").read_text(), "tmpfs")
    result = dict(series=tag, host=host, sender=sender)
    events = [json.loads(line) for line in path(".sockets").read_text().splitlines()]
    by_kind = {"control": set(), "data": set()}
    for event in events:
        require((event["local_ip"], event["peer_ip"]) == (local, peer), "endpoint")
        server = event["local_port" if sender else "peer_port"]
        require(server == 49437 or 59437 <= server < 59437 + lanes, "port")
        require(event["tcp_info_present"] and event["retrans_total"] == 0
                and event["bytes_retrans"] == 0, "missing or retransmitted socket")
        by_kind["control" if server == 49437 else "data"].add(event["socket_cookie"])
    require(len(events) == 6 * lanes and all(len(x) == 3 * lanes for x in by_kind.values()),
            "incomplete socket coverage")
    result["socket_count"] = len(events)
    if sender:
        prefix = "CPNETFLUX_TCP_KERNEL_PACING "
        receipts = [json.loads(line[len(prefix):]) for line in path(".server").read_text().splitlines()
                    if line.startswith(prefix)]
        require(sorted(x["lane"] for x in receipts) == sorted(list(range(lanes)) * 3),
                "pacing coverage")
        require(all(x["effective_ceiling_bytes_per_second"] == rate and x["enabled"]
                    and not x["application_pacer_enabled"] for x in receipts), "pacing readback")
    rows = []
    for suffix in ([""] if sender else [".1", ".2", ".3"]):
        require(path(suffix + ".sha").read_text().strip() == DIGEST, "SHA-256")
        a, b = [counters(path(suffix + ext), local, peer) for ext in (".before", ".after")]
        require(all(b[k] == a[k] for k in (*ERRORS, "retrans")), "counter delta")
        if sender:
            continue
        info = json.loads(path(suffix + ".json").read_text())
        require(info["result"] == "pass" and info["actual_transport"] == "v3"
                and info["data_transport"] == "tcp", "task")
        require(info["bytes_transferred"] == info["bytes_total"] == SIZE
                and info["summary_tree_hash_source"] == "verified_chunks"
                and info["tree_hash"] == "crc32c:fbab9e0c", "coverage or CRC")
        endpoints = info["lane_endpoints"]
        require(len(endpoints) == lanes and all(x["data_local_address"] == local
                and x["data_peer_address"] == peer for x in endpoints), "DATA bind")
        queues = {x["planned_rx_queue"] for x in endpoints}
        require(None not in queues and len(queues) == lanes, "queue plan")
        elapsed = float(path(suffix + ".time").read_text().split()[0])
        rows.append(dict(seconds=elapsed, goodput=SIZE*8e-9/elapsed,
                         application=SIZE*8e-9/info["elapsed_seconds"],
                         nic_rx=(b["rx_bytes_phy"]-a["rx_bytes_phy"])*8e-9/elapsed))
    if rows:
        result["samples"] = rows
        result["medians"] = {k: median(r[k] for r in rows) for k in rows[0]}
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("host", type=int, choices=(1, 2))
    args = parser.parse_args()
    series = [("tuned1", 1, 8, 1400000000), ("socket2", 2, 10, 1200000000)]
    print(json.dumps([audit(args.root, args.host, *case) for case in series], indent=2))
