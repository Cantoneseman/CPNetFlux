"""Recompute matched throughput, queue pressure, and process cycle shares from compact evidence."""
import csv
import statistics
import sys
from collections import defaultdict
from pathlib import Path

root=Path(sys.argv[1]) if len(sys.argv)>1 else Path(__file__).resolve().parent
def rows(name):
    with (root/(name+".csv")).open() as f:
        return list(csv.DictReader(f))

def med(group,key):
    return statistics.median(float(x[key]) for x in group)

data=rows("samples")
ok=[r for r in data if not r["exclude"]]
assert len({(r["batch"],r["label"]) for r in data})==len(data)
for role,rs in [("all",data),("valid",ok),("stock",[r for r in ok if r["phase"]=="0"])]:
    print(role,len(rs),sum(int(r["bytes"]) for r in rs)//2**30,"GiB",sum(int(r["files"]) for r in rs),"files")
rounds=defaultdict(dict)
for r in ok:
    if r["phase"]=="0":
        rounds[r["work"],r["src"],r["batch"],r["rep"]][r["mode"]]=r
matched=defaultdict(list)
for (work,src,batch,rep),group in rounds.items():
    if set(group)=={"cp","copy","q8"}:
        matched[work,src].append(group)

table=["# CPNetFlux 安装版完整配对与诊断", "",
       "每组保留同批、同负载、同方向、同轮的三种策略均有效的记录。R1 和 R2 表示发送端。速率、CPU、重传、缺缓冲及变化均取中位。变化按每轮速率比计算。",
       "", "|负载|发送端|策略|组数|Gbps|最小–最大|同轮相对 cp|胜|用户秒/GiB|内核秒/GiB|重传段|缺缓冲次数|",
       "|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|"]
for (work,src),groups in sorted(matched.items()):
    for mode in ("cp","copy","q8"):
        rs=[g[mode] for g in groups]
        rates=[float(r["gbps"]) for r in rs]
        ratios=[float(g[mode]["gbps"])/float(g["cp"]["gbps"])-1 for g in groups]
        diff=f"{statistics.median(ratios):+.1%}" if mode!="cp" else "—"
        wins=str(sum(a>0 for a in ratios)) if mode!="cp" else "—"
        table.append(f'|{work}|R{src}|{mode}|{len(rs)}|{med(rs,"gbps"):.2f}|{min(rates):.2f}–{max(rates):.2f}|{diff}|{wins}|'
                     f'{med(rs,"user_cpu_gib"):.2f}|{med(rs,"sys_cpu_gib"):.2f}|{med(rs,"retrans"):g}|{med(rs,"oob"):g}|')
table+=["","## 1 GiB 单文件队列诊断","","等待时长为每次传输所有通道累计的线程秒，再跨轮取中位。满队列范围数按峰值至少达到队列深度乘 256 KiB 计算。",
        "", "|发送端|策略|Gbps|范围达满/总数|生产者等候次数|生产者等候秒|消费者等候秒|写入许可等候秒|",
        "|---|---|---:|---:|---:|---:|---:|---:|"]
for src in ("1","2"):
    for mode in ("q2","q8","q16","cap","p8"):
        rs=[r for r in ok if r["batch"]=="rx-trial" and r["src"]==src and r["mode"]==mode]
        sums=lambda k:sum(int(r[k]) for r in rs)
        table.append(f'|R{src}|{mode}|{med(rs,"gbps"):.2f}|{sums("full_ranges")}/{sums("ranges")}|'
                     f'{med(rs,"pipeline_producer_waits"):g}|{med(rs,"pipeline_producer_wait_seconds"):.3f}|'
                     f'{med(rs,"pipeline_consumer_wait_seconds"):.3f}|{med(rs,"admission_s"):.3f}|')

table+=["","## R2 接收进程的周期采样","","按有效样本汇总。锁慢路径与缺页分类重叠。采样计时不参与吞吐表。","",
        "|策略|次数|样本|缺页和 shmem|复制|网络|IRQ|页缓存锁慢路径|配额锁慢路径|",
        "|---|---:|---:|---:|---:|---:|---:|---:|---:|"]
profiles=rows("profiles")
assert {(r["batch"],r["label"],r["exclude"]) for r in profiles}=={
       (r["batch"],r["label"],r["exclude"]) for r in data if int(r["profiled"])}
for mode in ("cp","copy","q8"):
    rs=[r for r in profiles if not r["exclude"] and r["mode"]==mode and r["src"]=="1"]
    if not rs: continue
    sums=lambda k:sum(int(r[k]) for r in rs)
    n=sums("samples")
    table.append(f"|{mode}|{len(rs)}|{n}|"+'|'.join(f"{sums(k)/n:.2%}" for k in
        ("fault","copy","network","irq","page_cache_slow","quota_slow"))+"|")
(root/"matched.md").write_text("\n".join(table)+"\n")
