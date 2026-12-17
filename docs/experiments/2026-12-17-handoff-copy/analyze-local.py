"""Audit and summarize the separately timed local mechanism controls."""
from pathlib import Path
import csv,hashlib,json,statistics as st
base=Path(__file__).resolve().parent
rows=[]
receipts=[]
for host in ("r1","r2"):
    receipt=json.loads((base/f"first-touch-{host}.json").read_text())
    receipts.append(receipt)
    assert receipt["head"]=="7f6140e2b1e56d8e580b5109efc6d0c6908e21a7"
    assert receipt["returncode"]==0 and receipt["same_sampled_config"] and receipt["new_swapout"]==0
    raw=[json.loads(x) for x in (base/f"first-touch-{host}.jsonl").read_text().splitlines()]
    assert len(raw)==12
    for i in range(3):
        r=[x for x in raw if x["round"]==i and "pass" in x]
        assert [x["pass"] for x in r]==["first","resident","remap"]
        assert all(x["bytes"]==x["verified_bytes"]==16*2**30 and x["verified"] and not x["major_faults"] for x in r)
        assert all(x["frame_bytes"]==262144 and x["lanes"]==8 and x["pool_candidates"]==24 for x in r)
        assert any(x.get("cleanup") for x in raw if x["round"]==i)
        for x in r:
            assert abs(x["write_gbps"]-x["bytes"]*8e-9/x["write_seconds"])<1e-5
            row=dict(host=host,**{k:v for k,v in x.items() if k!="nodes"})
            row["nodes"]=json.dumps(x["nodes"],separators=(",",":"))
            rows.append(row)
assert receipts[0]["hashes"]==receipts[1]["hashes"]
for path,expected in receipts[0]["hashes"].items():
    if path=="binary": continue
    repo=base.parents[2]
    assert hashlib.sha256((repo/path).read_bytes()).hexdigest()==expected,path
with (base/"first-touch.csv").open("w") as f:
    writer=csv.DictWriter(f,list(rows[0]),lineterminator="\n")
    writer.writeheader();writer.writerows(rows)
for host in ("r1","r2"):
    for name in ("first","resident","remap"):
        selected=[r for r in rows if r["host"]==host and r["pass"]==name]
        print(host,name,{k:round(st.median(r[k] for r in selected),6) for k in
            ("write_gbps","write_seconds","minor_faults","user_seconds","system_seconds","setup_seconds","remap_seconds")})
