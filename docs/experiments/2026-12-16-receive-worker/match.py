"""CPNetFlux worker results. Derive paired and per-window metrics from the two CSV files."""
import csv, statistics as st, sys
from collections import defaultdict
from pathlib import Path
root=Path(sys.argv[1]) if len(sys.argv)>1 else Path(__file__).resolve().parent
def read(name):
    with (root/name).open() as f:
        return list(csv.DictReader(f))
def mid(rows,key):
    return st.median(float(r[key]) for r in rows)
data=read("samples.csv")
valid=[r for r in data if not r["exclude"]]
for label,rows in [("all",data),("valid",valid),("stock",[r for r in valid if r["phase"]=="0"])]:
    print(label,len(rows),sum(int(r["bytes"]) for r in rows)//2**30,"GiB",sum(int(r["files"]) for r in rows),"files")
pairs=defaultdict(dict)
for r in valid:
    if r["phase"]=="1": continue
    group=pairs[r["work"],r["src"],r["batch"],r["rep"]]
    assert r["mode"] not in group
    group[r["mode"]]=r
table=["# CPNetFlux 安装版配对结果","",
       "按同一批次、负载、方向和轮次的两条路径配对。worker 和 q8 参与的批次不同。计时包含完整下载进程，关闭阶段计时。速度、CPU、切换、重传与缺缓冲均以配对样本的中位展示。相对变化先逐对求比值，再取中位。","",
       "|负载|发送端|对照|组数|cp Gbps|对照 Gbps|同轮变化|对照胜|内核秒/GiB cp → 对照|主动切换 cp → 对照|重传段 cp → 对照|缺缓冲 cp → 对照|",
       "|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|"]
for work in ("large","multi","one"):
    for src in "12":
        for mode in ("worker","q8"):
            gs=[g for (k,h,_,_),g in pairs.items() if k==work and h==src and "cp" in g and mode in g]
            if not gs:continue
            ratio=[float(g[mode]["gbps"])/float(g["cp"]["gbps"])-1 for g in gs]
            a,b=[g["cp"] for g in gs],[g[mode] for g in gs]
            def compare(k,fmt="g"):
                return f"{mid(a,k):{fmt}} → {mid(b,k):{fmt}}"
            table.append(f'|{work}|R{src}|{mode}|{len(gs)}|{mid(a,"gbps"):.2f}|{mid(b,"gbps"):.2f}|'
                         f'{st.median(ratio):+.1%}|{sum(x>0 for x in ratio)}|{compare("sys_cpu_gib",".2f")}|'
                         f'{compare("switches")}|{compare("retrans")}|{compare("oob")}|')
table+=["","## R2 接收一个 8 GiB 文件的分段观测","",
        "每轮 16 个范围，每范围 8 段。按文件偏移分为前后各 8 个范围。比例为节点 0 和节点 1 中完成字节较少者的份额，按各列单独计算。前后表示文件顺序，未按完成时刻作全局排序。每段用时按范围内独立时钟计算，首段包含范围初始化。","",
        "|批次|轮次|策略|Gbps|内核秒/GiB|全程少数侧 %|前 8 范围 %|后 8 范围 %|每 64 MiB 用时中位 ms|",
        "|---|---:|---|---:|---:|---:|---:|---:|---:|"]
windows=defaultdict(list)
for w in read("windows.csv"):
    if not w["exclude"]:windows[w["batch"],w["label"]].append(w)
observations=defaultdict(list)
for r in valid:
    if r["phase"]=="0":continue
    steps=windows[r["batch"],r["label"]]
    assert sum(int(w["bytes"]) for w in steps)==int(r["bytes"])
    for node in ("0","1"):
        assert sum(int(w["node"+node]) for w in steps)==int(r["node"+node+"_bytes"])
    if r["work"]!="large" or r["src"]!="1":continue
    assert len(steps)==128 and int(r["node_other_bytes"])==0
    low=[w for w in steps if int(w["offset"])<4<<30]
    high=[w for w in steps if int(w["offset"])>=4<<30]
    assert len(low)==len(high)==64
    def minority(rows):
        return 100*min(sum(int(w[k]) for w in rows) for k in ("node0","node1"))/sum(int(w["bytes"]) for w in rows)
    table.append(f'|{r["batch"]}|{r["rep"]}|{r["mode"]}|{float(r["gbps"]):.2f}|{float(r["sys_cpu_gib"]):.2f}|'
                 f'{minority(steps):.1f}|{minority(low):.1f}|{minority(high):.1f}|{mid(steps,"seconds")*1000:.1f}|')
    observations[r["mode"]].append((minority(steps),float(r["gbps"])))
for mode,points in observations.items():
    if len(points)>=3 and len(set(x for x,y in points))>1:
        print(mode,len(points),"Pearson",round(st.correlation(*zip(*points)),3))
(root/"matched.md").write_text("\n".join(table)+"\n")
cohort=[(x,y) for pairs in observations.values() for x,y in pairs]
if len(cohort)>2:
    print("pooled",len(cohort),round(st.correlation(*zip(*cohort)),3))
for mode in ("worker","first","group"):
    rows=[r for r in valid if r["batch"]=="rx-group-nodes" and r["mode"]==mode]
    if rows:
        print(mode,"group trial",len(rows),mid(rows,"gbps"),mid(rows,"minor_pct"))
