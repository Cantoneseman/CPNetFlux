"""Run the local allocation control from the CPNetFlux root, with an unused output prefix."""
import hashlib, json, os, resource, subprocess as sp, sys
from pathlib import Path
out=Path(sys.argv[1])
assert out.is_absolute() and not out.with_suffix(".json").exists()
repo=Path.cwd()
assert (repo/"include/cpnetflux/core/io/receive_handoff.h").is_file()
def command(*argv):
    return sp.check_output(argv, text=True).strip()
def snapshot():
    dev="eno17095np0"
    address=next(a["local"] for link in json.loads(command("ip","-j","-4","addr","show","dev",dev))
                 for a in link["addr_info"] if a["local"] in ("192.168.100.1","192.168.100.2"))
    peer="192.168.100."+str(3-int(address.rsplit(".",1)[1]))
    checks=[
      "ip route get "+peer+" from "+address,
      "ip -o link show "+dev,"ethtool -g "+dev,"ethtool -l "+dev,
      "ethtool -k "+dev,"ethtool -c "+dev,
      "ethtool -x "+dev+" | grep -E '^[[:space:]]*[0-9]+:'",
      "tc qdisc show dev "+dev,
      "sysctl net.ipv4.tcp_congestion_control net.ipv4.tcp_rmem net.ipv4.tcp_wmem net.core.rmem_max net.core.wmem_max",
      "findmnt -n -o FSTYPE,OPTIONS /dev/shm",
      "cat /sys/kernel/mm/transparent_hugepage/shmem_enabled",
    ]
    return {c:command("bash","-eo","pipefail","-c",c) for c in checks}
def state():
    s=os.statvfs("/dev/shm")
    vm=dict(line.split() for line in Path("/proc/vmstat").read_text().splitlines())
    return dict(tmpfs_free=s.f_bavail*s.f_frsize,swapout=int(vm["pswpout"]),
      load=Path("/proc/loadavg").read_text().strip())
sources=["docs/experiments/2026-12-17-handoff-copy/first-touch.cpp",
         "include/cpnetflux/core/io/receive_handoff.h",
         "include/cpnetflux/core/io/receive_locality.h",
         "include/cpnetflux/common/status.h"]
binary=Path(sys.argv[2]).resolve()
hashes={p:hashlib.sha256(Path(p).read_bytes()).hexdigest() for p in sources}
hashes["binary"]=hashlib.sha256(binary.read_bytes()).hexdigest()
stamp=dict(hostname=command("hostname"),head=command("git","rev-parse","HEAD"),
           hashes=hashes,argv=[str(binary),str(16*2**30),"3"],
           before_config=snapshot(),before=state())
sp.run(["git","diff","--quiet","HEAD"],check=True)
with out.with_suffix(".jsonl").open("x") as f:
    p=sp.run(stamp["argv"],stdout=f,check=False,timeout=300)
stamp.update(returncode=p.returncode,after=state(),after_config=snapshot())
stamp["same_sampled_config"]=stamp["before_config"]==stamp["after_config"]
stamp["new_swapout"]=stamp["after"]["swapout"]-stamp["before"]["swapout"]
out.with_suffix(".json").write_text(json.dumps(stamp,indent=2)+"\n")
assert p.returncode==0 and stamp["same_sampled_config"] and stamp["new_swapout"]==0,stamp
rows=[json.loads(s) for s in out.with_suffix(".jsonl").read_text().splitlines()]
assert len(rows)==12
for i in range(3):
    passes=[r for r in rows if r["round"]==i and "pass" in r]
    assert [r["pass"] for r in passes]==["first","resident","remap"]
    assert all(r["verified"] and r["verified_bytes"]==16*2**30 and not r["major_faults"] and r["pool_candidates"]==24 for r in passes)
    assert any(r.get("cleanup") for r in rows if r["round"]==i)
print(json.dumps({k:stamp[k] for k in ("hostname","head","returncode","same_sampled_config","new_swapout")}))
