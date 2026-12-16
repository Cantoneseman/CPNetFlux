"""Derive matched process results and 50 ms cross-lane progress from the compact CSV files."""
from collections import defaultdict
from pathlib import Path
import csv, statistics as st, sys
root=Path(sys.argv[1]) if len(sys.argv)>1 else Path(__file__).resolve().parent

def read(name):
    with (root/name).open() as f:
        return list(csv.DictReader(f))

def mid(rows,key):
    return st.median(float(r[key]) for r in rows)

data=read("samples.csv")
valid=[r for r in data if not r["exclude"]]
for name,rows in [("all",data),("valid",valid),("stock",[r for r in valid if r["phase"]=="0"])]:
    print(name,len(rows),sum(int(r["bytes"]) for r in rows)//2**30,"GiB",sum(int(r["files"]) for r in rows),"files")
groups=defaultdict(dict)
for r in valid:
    if r["phase"]=="1": continue
    g=groups[r["work"],r["src"],r["batch"],r["rep"]]
    assert r["mode"] not in g
    g[r["mode"]]=r
table=["# CPNetFlux 安装版配对及分段诊断","",
       "同一批次、负载、方向和轮次的三种接收路径都有效才纳入配对。关闭阶段计时和采样。速率、内核秒、主动上下文切换、重传段、接收缺缓冲和配对变化均取中位。R1 和 R2 表示发送端。",
       "", "|负载|发送端|策略|组数|有效 Gbps|最小–最大|同轮相对 cp|胜 cp|内核秒/GiB|主动切换|重传段|缺缓冲|",
       "|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|"]
for work in ("large","multi","one"):
    for src in "12":
        gs=[g for (k,h,_,_),g in groups.items() if k==work and h==src and set(g)=={"cp","worker","pool"}]
        if not gs:continue
        for mode in ("cp","worker","pool"):
            rs=[g[mode] for g in gs]
            rates=[float(r["gbps"]) for r in rs]
            ratio=[float(g[mode]["gbps"])/float(g["cp"]["gbps"])-1 for g in gs]
            diff=f"{st.median(ratio):+.1%}" if mode!="cp" else "—"
            wins=str(sum(x>0 for x in ratio)) if mode!="cp" else "—"
            table.append(f'|{work}|R{src}|{mode}|{len(gs)}|{mid(rs,"gbps"):.2f}|{min(rates):.2f}–{max(rates):.2f}|'
                         f'{diff}|{wins}|{mid(rs,"sys_cpu_gib"):.2f}|{mid(rs,"switches"):g}|{mid(rs,"retrans"):g}|{mid(rs,"oob"):g}|')
        delta=[float(g["pool"]["gbps"])/float(g["worker"]["gbps"])-1 for g in gs]
        print("pool/worker",work,src,len(gs),f"{st.median(delta):+.1%}",sum(x>0 for x in delta))
table+=["","## 共享时钟诊断","",
        "每个下载有独立的单调时钟起点。每帧归入完成时所在的 50 ms 区间，汇总八通道。同一下载内首尾区间可能不完整，计算分段指标时排除。分散比例为每个区间两节点较少的一侧完成的字节数之和除以这些区间内全部字节。全程比例直接以所有字节计算。线程数只计独立接收线程，cp 直接使用原通道线程。排队时长是所有任务在线程池中累计等候的时间。","",
        "|批次|负载|发送端|轮次|策略|Gbps|范围|接收线程|最多范围/线程|排队 ms|全程较少侧 %|分段较少侧 %|",
        "|---|---|---|---:|---|---:|---:|---:|---:|---:|---:|---:|"]
ticks=defaultdict(list)
for w in read("ticks.csv"):
    if not w["exclude"]:ticks[w["batch"],w["label"]].append(w)
traces=[]
for r in valid:
    if r["phase"]=="0":continue
    rows=ticks[r["batch"],r["label"]]
    assert [int(w["tick"]) for w in rows]==list(range(int(rows[0]["tick"]),int(rows[-1]["tick"])+1))
    assert sum(int(w["bytes"]) for w in rows)==int(r["bytes"])
    assert all(int(w["node0"])+int(w["node1"])+int(w["other"])==int(w["bytes"]) for w in rows)
    assert all(0<=int(w["lanes"])<=8 and int(w["other"])==0 for w in rows)
    core=rows[1:-1]
    def minority(ws):
        return 100*sum(min(int(x["node0"]),int(x["node1"])) for x in ws)/sum(int(x["bytes"]) for x in ws)
    assert core
    table.append(f'|{r["batch"]}|{r["work"]}|R{r["src"]}|{r["rep"]}|{r["mode"]}|{float(r["gbps"]):.2f}|'
                 f'{r["ranges"]}|{r["worker_tids"]}|{r["max_ranges_per_worker"]}|{1000*float(r["pool_wait_s"]):.3f}|'
                 f'{float(r["minor_pct"]):.1f}|{minority(core):.1f}|')
    if r["src"]=="1" and r["work"]=="large":
        traces.append((minority(core),float(r["gbps"])))
if len(traces)>2 and len(set(x for x,y in traces))>1:
    print("R2 receive 8 GiB",len(traces),"Pearson",round(st.correlation(*zip(*traces)),3))
(root/"matched.md").write_text("\n".join(table)+"\n")
