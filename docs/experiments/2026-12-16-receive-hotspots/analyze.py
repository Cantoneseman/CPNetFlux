"""Audit CPNetFlux V3 TCP rx-* trials, including partial runs. Run with Python 3.11+."""
import csv, hashlib, json, os, re, statistics, sys
from pathlib import Path
from collections import Counter, defaultdict

base = Path(os.environ.get("CPNETFLUX_RX_ARTIFACTS", "/home/Su/experiments/CPNetFlux/2026-12-16-receive-hotspots"))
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
    assert not cp["data_tls_verified"] and not cp["control_tls_verified"]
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
               "old":"off","cp":"off","prev":"adaptive"}.get(alg, "inline"+alg[1:] if alg.startswith("i") else alg[1:])
    assert q.get("prepare",setting) == setting
    assert phase != path.parent.name.startswith("rx-stock")
    delta = lambda h, k: r["after"][h][0][k] - r["before"][h][k]
    tx, rx = r["after"][src][1], r["after"][dst][1]
    ctl = 46500 if rev == "ed258e08c" else 46501
    p0 = 59000 if rev == "ed258e08c" else 59016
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
    # The observer sees sockets closed during a run. Keep an independent
    # whole-interface check for concurrent flows that did not close.
    forward = (delta(src,"tx_bytes"), delta(dst,"rx_bytes"))
    reverse = (delta(src,"rx_bytes"), delta(dst,"tx_bytes"))
    if min(forward)<n or max(forward)>1.10*n or max(reverse)>0.02*n:
        reasons.append("interface_bytes")
    c = q["client"]
    val = dict(batch=path.parent.name, label=path.stem, revision=rev, src=src, work=dataset, rep=r["i"],
               mode=alg, setting=setting, phase=int(phase), exclude=",".join(reasons), bytes=n,
               seconds=q["seconds"], gbps=n*8e-9/q["seconds"], files=len(ref["hashes"]),
               flows=len(data), acked=ack, received=got, tx_bytes=delta(src,"tx_bytes"),
               rx_bytes=delta(dst,"rx_bytes"),
               src_rx_bytes=reverse[0], dst_tx_bytes=reverse[1], rx_discards_phy=delta(dst,"rx_discards_phy"),
               oob=delta(dst,"rx_out_of_buffer"), missed=delta(dst,"rx_missed_errors"),
               retrans=add("retrans_total"), retrans_bytes=add("bytes_retrans"),
               rwnd_pct=100*add("rwnd_limited_us")/max(1,add("busy_time_us")),
               sndbuf_pct=100*add("sndbuf_limited_us")/max(1,add("busy_time_us")),
               sys_cpu_gib=c["ru_stime"]*2**30/n, user_cpu_gib=c["ru_utime"]*2**30/n,
               rx_host_s=delta(dst,"cpu"), tx_host_s=delta(src,"cpu"),
               minor_faults=c["ru_minflt"], major_faults=c["ru_majflt"], switches=c["ru_nvcsw"],
               tree_crc=cp["tree_hash"], independent_s=r["target"]["seconds"],
               list_sha256=ref["sha"], raw_sha256=digest(path))
    val["softnet_drops"]=delta(dst,"softnet")
    val["profiled"]=int(q["profile"])
    assert q["profile"] == path.parent.name.startswith("rx-perf")
    if phase:
        mapped = [x["mapped_write"] for x in cp["file_timings"]]
        assert mapped and all(x["active_mapped_bytes"]==0 and x["map_calls"]==x["unmap_calls"] for x in mapped)
        assert sum(x["direct_received_bytes"] for x in mapped) == n
        pages = [x["page_preparation"] for x in mapped]
        for k in ("batches","bytes","failures","waits","wait_seconds","cpu_seconds","prepare_seconds",
                  "guard_exits","bypass_bytes","inline_batches","incoming_reordered","samples","low_window","backlog","adjustments","node0_samples","node1_samples","preferred_batches"):
            val["prep_"+k] = sum(x.get(k,0) for x in pages)
        val["peak"] = max(x["peak"] for x in pages)
        val["cap"] = median(x["limit"] for x in pages)
        val["node"] = ",".join(map(str,sorted({x.get("preferred_node",-1) for x in pages})))
        assert val["prep_failures"] == 0
        if alg.startswith("f"): assert val["peak"] <= int(alg[1:])
        if alg in ("cp","old","local") or (alg=="ahead" and src=="2"): assert val["prep_batches"] == 0
        else:
            assert val["prep_bytes"]+val["prep_bypass_bytes"] == n and val["peak"] <= 8
            assert val["prep_guard_exits"] <= len(ref["hashes"])
            if val["prep_bypass_bytes"]:assert val["prep_guard_exits"] > 0
            if alg.startswith("i"):
                assert val["peak"] <= int(alg[1:])
                assert val["prep_inline_batches"] == val["prep_batches"] > 0
            if alg not in ("auto","ahead"):
                assert not val["prep_guard_exits"] and not val["prep_bypass_bytes"]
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
        for f in sorted(d.glob("?????????.json")):
            if not re.fullmatch("[a-f0-9]{9}",f.stem): continue
            stamps=load(f)
            assert stamps["1"]==stamps["2"] and stamps["1"].startswith(f.stem)
            revs[f.stem]=stamps["1"].splitlines()
        assert len(revs) in (1,2) and "ed258e08c" in revs
        new=next((k for k in revs if k!="ed258e08c"),"ed258e08c")
        assert revs[new][1:-4]==revs["ed258e08c"][1:-4]
        trials=sorted(d.glob("*-[12]-[0-9]*-*.json"))
        assert trials
        for f in trials:
            rows.append(trial(f,"ed258e08c" if f.stem.endswith(("-old","-prev")) else new))
        env={}
        for h,host in start.items():
            env[h]={k:v for k,v in host.items() if k.startswith(
                ("ip route","sysctl","ethtool -l","ethtool -g","findmnt","numa_online","memory_allowed"))}
            env[h]["mtu"]=int(re.search(r"mtu (\d+)",host["ip -o link show eno17095np0"])[1])
        evidence[batch]=dict(revisions=revs,environment=env, snapshot_sha256=digest(d/"start.json"),
                             end_sha256=digest(d/"end.json"), count=len(trials), cleaned=True,
                             sources={f.stem:load(f)["hashes"] for f in sorted(d.glob("*-source-*.json"))})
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
    # Diagnostic process time includes perf, never include it in ordinary results.
    hot=[]
    for row in rows:
        if not row['profiled']: continue
        folder=base/(row["batch"]+"-counts")
        stackfile=folder/(row['label']+".json")
        report=load(stackfile)
        n=report['samples']
        assert n>0 and n==sum(v for k,v in report['processes'].items() if k.startswith('cpnetflux'))
        a=report['exclusive']
        locks=report['spin']
        slow=report['contended']
        leaf=report['leaf']
        assert n==sum(v for k,v in a.items() if not k.startswith("spin_in_"))
        hot.append(dict(batch=row["batch"],label=row["label"],src=row["src"],work=row["work"],
            exclude=row["exclude"],samples=n,minor_faults=row["minor_faults"],
            fault=a.get("fault",0),copy=a.get("copy",0),irq=a.get("irq",0),network=a.get("network",0),
            unmap=a.get("unmap",0),rest=a.get("rest",0),spin_in_fault=a.get("spin_in_fault",0),
            page_cache_lock=locks.get("shmem_add_to_page_cache",0),
            quota_lock=locks.get("dquot_add_space",0)+locks.get("__dquot_alloc_space",0),
            page_cache_slow=slow["shmem_add_to_page_cache"],
            quota_slow=slow["dquot_add_space"]+slow["__dquot_alloc_space"],
            slowpath=leaf.get("native_queued_spin_lock_slowpath",0),
            unlock_irq=leaf.get("_raw_spin_unlock_irq",0),
            shmem_fault=report["stack"]["shmem_fault"],
            shmem_alloc=report["stack"]["shmem_alloc_and_add_folio"],
            shmem_insert=report["stack"]["shmem_add_to_page_cache"],
            shmem_acct=report["stack"]["shmem_inode_acct_blocks"],
            stack_sha256=digest(stackfile)))
    if hot:
        with (output/"profiles.csv").open("w") as stream:
            csvout=csv.DictWriter(stream,fieldnames=hot[0],lineterminator="\n")
            csvout.writeheader()
            csvout.writerows(hot)
    for batch in sorted({r["batch"] for r in hot}):
        for work in ("large","multi"):
            for src in ("1","2"):
                selected=[r for r in hot if r["batch"]==batch and r["work"]==work and r["src"]==src and not r["exclude"]]
                n=sum(r["samples"] for r in selected)
                if n:
                    print(batch,work,src,n," ".join(k+"=%.2f"%(100*sum(r[k] for r in selected)/n) for k in ("fault","page_cache_lock","quota_lock","copy","network","irq","slowpath","page_cache_slow","quota_slow","shmem_alloc","shmem_insert","shmem_acct")))
    table=["|批次|负载|发送端|策略|次数|Gbps 中位|最小–最大|相对同轮直收中位变化|胜/配对|接收内核秒/GiB|窗口受限 %|重传段中位|缺缓冲次数中位|",
           "|---|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|"]
    for key,rs in sorted(groups.items()):
        batch,work,src,alg=key
        if rs[0]["profiled"]:continue
        mid=lambda k:median(r[k] for r in rs)
        speed=[r["gbps"] for r in rs]
        cp={r["rep"]:r["gbps"] for r in groups.get((batch,work,src,"cp"),[])}
        changes=[r["gbps"]/cp[r["rep"]]-1 for r in rs if r["rep"] in cp and alg!="cp"]
        change=f"{median(changes):+.1%}" if changes else "—"
        wins=f"{sum(v>0 for v in changes)}/{len(changes)}" if changes else "—"
        table.append(f'|{batch}|{work}|R{src}|{alg}|{len(rs)}|{median(speed):.2f}|{min(speed):.2f}–{max(speed):.2f}|{change}|{wins}|{mid("sys_cpu_gib"):.2f}|{mid("rwnd_pct"):.1f}|{mid("retrans"):g}|{mid("oob"):g}|')
    (output/"results.md").write_text("\n".join(table)+"\n")
    print("\n".join(table[2:]))
    # Compare both adaptive settings in the same direction, workload and round.
    matches=[]
    for key, rs in sorted(groups.items()):
        batch,work,src,alg=key
        if alg!="auto":continue
        prev={x["rep"]:x for x in groups.get((batch,work,src,"prev"),[])}
        cp={x["rep"]:x for x in groups.get((batch,work,src,"cp"),[])}
        for x in rs:
            if x["rep"] not in prev:continue
            y=prev[x["rep"]]
            pair=dict(batch=batch,work=work,src=src,rep=x["rep"],before=y["gbps"],after=x["gbps"],
                      change_pct=100*(x["gbps"]/y["gbps"]-1),kernel_before=y["sys_cpu_gib"],
                      kernel_after=x["sys_cpu_gib"],retrans_before=y["retrans"],retrans_after=x["retrans"],
                      oob_before=y["oob"],oob_after=x["oob"],exits=x.get("prep_guard_exits",""),
                      bypass_bytes=x.get("prep_bypass_bytes",""),direct=cp.get(x["rep"],{}).get("gbps",""))
            matches.append(pair)
    if matches:
        with (output/"pairs.csv").open("w") as f:
            writer=csv.DictWriter(f,fieldnames=matches[0],lineterminator="\n")
            writer.writeheader()
            writer.writerows(matches)
    for group in sorted({(x["batch"],x["work"],x["src"]) for x in matches}):
        cases=[x for x in matches if (x["batch"],x["work"],x["src"])==group]
        print("adaptive",group,"n",len(cases),"wins",sum(x["change_pct"]>0 for x in cases),
              "delta_pct",round(median(x["change_pct"] for x in cases),2),
              "retrans", *(median(x[k] for x in cases) for k in ("retrans_before","retrans_after")))
    print("GiB",sum(r["bytes"] for r in rows)/2**30,"files",sum(r["files"] for r in rows))
    print("valid GiB",sum(r["bytes"] for r in rows if not r["exclude"])/2**30,
          "files",sum(r["files"] for r in rows if not r["exclude"]))

if __name__=="__main__":
    main(sys.argv[1:])
