"""Audit CPNetFlux V3 TCP rx-* trials, including partial runs. Run with Python 3.11+."""
import csv, hashlib, json, os, re, statistics, sys
from pathlib import Path
from collections import Counter, defaultdict

base = Path(os.environ.get("CPNETFLUX_RX_ARTIFACTS", "/home/Su/experiments/CPNetFlux/2026-12-15-receive-pipeline"))
load = lambda f: json.loads(f.read_text())
digest = lambda f: hashlib.sha256(f.read_bytes()).hexdigest()
median = statistics.median

def trial(path, rev):
    r = load(path)
    q = r["result"]
    cp = q["report"]
    src = str(r["src"])
    dst = str(3 - int(src))
    dataset, alg, n = r["k"], r["alg"], r["bytes"]
    ref = load(path.parent / f"{dataset}-source-{src}.json")
    assert ref["hashes"] == r["target"]["hashes"] and ref["sha"] == r["target"]["sha"]
    assert q["rc"] == 0 and cp["result"] == "pass" and cp["bytes_transferred"] == n
    assert cp["completed_files"] == len(ref["hashes"]) and cp["automatic_tcp_download"]
    assert cp["checksum_algorithm"] == "crc32c" and cp["compression_policy"] == "off"
    assert cp["actual_transport"] == "v3" and cp["data_transport"] == "tcp"
    assert cp["data_frame_logical_bytes"] == 262144 and cp["connections"] == 8
    assert not cp["resume_skipped_bytes"] and not cp["recovery_payload_bytes"]
    assert not cp["receiver_policy"]["post_write_readback"]
    assert cp["summary_tree_hash_source"] == "verified_chunks"
    assert cp["tree_hash"].startswith("crc32c:")
    assert q["argv"][0].endswith(f"/{rev}/bin/cpnetflux")
    lanes = [x for x in cp["lane_endpoints"] if x["data_connections"]]
    assert len(lanes) == 8
    for x in lanes:
        assert x["data_local_address"] == "192.168.100." + dst
        assert x["data_peer_address"] == "192.168.100." + src
    assert q["argv"][q["argv"].index("--local-bind-address")+1] == "192.168.100." + dst
    phase = "--phase-timing" in q["argv"]
    setting = {"local":"local", "ahead":"local_adaptive","auto":"adaptive",
               "old":"off","cp":"off"}.get(alg, alg[1:])
    assert q.get("prepare",setting) == setting
    assert phase != path.parent.name.startswith("rx-stock")
    delta = lambda h, k: r["after"][h][0][k] - r["before"][h][k]
    tx, rx = r["after"][src][1], r["after"][dst][1]
    ctl = 46500 if alg == "old" else 46501
    p0 = 59000 if alg == "old" else 59016
    data = [x for x in tx if p0 <= x["local_port"] < p0+16]
    peers = [x for x in rx if p0 <= x["peer_port"] < p0+16]
    reasons = []
    if any(x["local_port"] != ctl and x not in data for x in tx) or any(
            x["peer_port"] != ctl and x not in peers for x in rx):
        reasons.append("shared")
    if len(data) != 8 or len(tx) != 16 or len(rx) != 16:
        reasons.append("flows")
    if Counter((x["local_port"],x["peer_port"]) for x in data) != Counter(
            (x["peer_port"],x["local_port"]) for x in peers):
        reasons.append("endpoints")
    assert all(x["tcp_info_present"] for x in data+peers)
    add = lambda k: sum(x[k] for x in data)
    ack = add("bytes_acked")
    got = sum(x["bytes_received"] for x in peers)
    if not (n <= ack <= 1.04*n and n <= got <= 1.04*n):
        reasons.append("bytes")
    for h in (src,dst):
        if delta(h,"swapout"): reasons.append("swap")
        if any(delta(h,k) for k in ("rx_errors","tx_errors","rx_crc_errors","rx_crc_errors_phy",
                "tx_errors_phy","rx_discards_phy","tx_discards_phy") if k in r["before"][h]):
            reasons.append("physical")
    c = q["client"]
    val = dict(batch=path.parent.name, label=path.stem, revision=rev, src=src, work=dataset, rep=r["i"],
               mode=alg, setting=setting, phase=int(phase), exclude=",".join(reasons), bytes=n,
               seconds=q["seconds"], gbps=n*8e-9/q["seconds"], files=len(ref["hashes"]),
               flows=len(data), acked=ack, received=got, tx_bytes=delta(src,"tx_bytes"),
               rx_bytes=delta(dst,"rx_bytes"), rx_discards_phy=delta(dst,"rx_discards_phy"),
               oob=delta(dst,"rx_out_of_buffer"), missed=delta(dst,"rx_missed_errors"),
               retrans=add("retrans_total"), retrans_bytes=add("bytes_retrans"),
               rwnd_pct=100*add("rwnd_limited_us")/max(1,add("busy_time_us")),
               sndbuf_pct=100*add("sndbuf_limited_us")/max(1,add("busy_time_us")),
               sys_cpu_gib=c["ru_stime"]*2**30/n, user_cpu_gib=c["ru_utime"]*2**30/n,
               rx_host_s=delta(dst,"cpu"), tx_host_s=delta(src,"cpu"),
               minor_faults=c["ru_minflt"], major_faults=c["ru_majflt"], switches=c["ru_nvcsw"],
               tree_crc=cp["tree_hash"], independent_s=r["target"]["seconds"],
               list_sha256=ref["sha"], raw_sha256=digest(path))
    if phase:
        mapped = [x["mapped_write"] for x in cp["file_timings"]]
        assert mapped and all(x["active_mapped_bytes"]==0 and x["map_calls"]==x["unmap_calls"] for x in mapped)
        assert sum(x["direct_received_bytes"] for x in mapped) == n
        pages = [x["page_preparation"] for x in mapped]
        for k in ("batches","bytes","failures","waits","wait_seconds","cpu_seconds","prepare_seconds",
                  "samples","low_window","backlog","adjustments","node0_samples","node1_samples","preferred_batches"):
            val["prep_"+k] = sum(x.get(k,0) for x in pages)
        val["peak"] = max(x["peak"] for x in pages)
        val["cap"] = median(x["limit"] for x in pages)
        val["node"] = ",".join(map(str,sorted({x.get("preferred_node",-1) for x in pages})))
        assert val["prep_failures"] == 0
        if alg.startswith("f"): assert val["peak"] <= int(alg[1:])
        if alg in ("cp","old","local") or (alg=="ahead" and src=="2"): assert val["prep_batches"] == 0
        else: assert val["prep_bytes"] == n and val["peak"] <= 8
    return val

def main(batches):
    if not __debug__:raise RuntimeError('checks require Python without -O')
    assert batches and len(set(batches))==len(batches)
    rows, evidence = [], {}
    for batch in batches:
        d=base/("rx-"+batch)
        start=load(d/"start.json")
        assert start == load(d/"end.json")
        assert all(load(d/f"clean{i}.json")["tmpfs"] for i in (1,2))
        for h in ("1","2"):
            assert "eno17095np0" in start[h][f"ip route get 192.168.100.{3-int(h)} from 192.168.100.{h}"]
        revs = {}
        for f in d.glob("?????????.json"):
            if not re.fullmatch("[a-f0-9]{9}",f.stem): continue
            stamps=load(f)
            assert stamps["1"]==stamps["2"] and stamps["1"].startswith(f.stem)
            revs[f.stem]=stamps["1"].splitlines()
        assert len(revs)==2 and "aeff166ab" in revs
        new=next(k for k in revs if k!="aeff166ab")
        assert revs[new][1:-4]==revs["aeff166ab"][1:-4]
        trials=sorted(d.glob("*-[12]-[0-9]*-*.json"))
        assert trials
        for f in trials:
            rows.append(trial(f,"aeff166ab" if f.stem.endswith("-old") else new))
        env={}
        for h,host in start.items():
            env[h]={k:v for k,v in host.items() if k.startswith(
                ("ip route","sysctl","ethtool -l","ethtool -g","findmnt","numa_online","memory_allowed"))}
            env[h]["mtu"]=int(re.search(r"mtu (\d+)",host["ip -o link show eno17095np0"])[1])
        evidence[batch]=dict(revisions=revs,environment=env, snapshot_sha256=digest(d/"start.json"),
                             end_sha256=digest(d/"end.json"), count=len(trials), cleaned=True,
                             sources={f.stem:load(f)["hashes"] for f in d.glob("*-source-*.json")})
    output=base/"audit"
    output.mkdir(exist_ok=True)
    (output/"evidence.json").write_text(json.dumps(evidence,indent=2)+"\n")
    with (output/"samples.csv").open("w") as f:
        out=csv.DictWriter(f, fieldnames=list(dict.fromkeys(k for row in rows for k in row)),lineterminator="\n")
        out.writeheader()
        out.writerows(rows)
    groups=defaultdict(list)
    for r in rows:
        if r["exclude"]:
            print("excluded",r["batch"],r["label"],r["exclude"])
        else:
            groups[r["batch"],r["work"],r["src"],r["mode"]].append(r)
    print("total",len(rows),"valid",sum(map(len,groups.values())))
    table=["|批次|负载|发送端|策略|次数|Gbps 中位|最小–最大|相对同轮直收中位变化|胜/配对|接收内核秒/GiB|窗口受限 %|重传段中位|缺缓冲次数中位|",
           "|---|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|"]
    for key,rs in sorted(groups.items()):
        batch,work,src,alg=key
        mid=lambda k:median(r[k] for r in rs)
        speed=[r["gbps"] for r in rs]
        cp={r["rep"]:r["gbps"] for r in groups.get((batch,work,src,"cp"),[])}
        changes=[r["gbps"]/cp[r["rep"]]-1 for r in rs if r["rep"] in cp and alg!="cp"]
        change=f"{median(changes):+.1%}" if changes else "—"
        wins=f"{sum(v>0 for v in changes)}/{len(changes)}" if changes else "—"
        table.append(f'|{batch}|{work}|R{src}|{alg}|{len(rs)}|{median(speed):.2f}|{min(speed):.2f}–{max(speed):.2f}|{change}|{wins}|{mid("sys_cpu_gib"):.2f}|{mid("rwnd_pct"):.1f}|{mid("retrans"):g}|{mid("oob"):g}|')
    (output/"results.md").write_text("\n".join(table)+"\n")
    print("\n".join(table[2:]))

if __name__=="__main__":
    main(sys.argv[1:])
