"""Test one-step predictability on subsequent R770-2 runs. Standard library only."""
import csv, statistics as st, sys
from pathlib import Path
from collections import defaultdict
root=Path(sys.argv[1]) if len(sys.argv)>1 else Path(__file__).resolve().parent
runs=defaultdict(list)
with (root/"ticks.csv").open() as f:
    for r in csv.DictReader(f):
        if not r["exclude"] and r["src"]=="1" and r["work"]=="large":
            runs[r["batch"],r["label"]].append(r)

def pairs(rows):
    # Every non-edge tick predicts the next full tick. No look ahead to
    # determine the next tick's active lanes. Keep slow and idle outcomes.
    for a,b in zip(rows[1:-2],rows[2:-1]):
        assert int(b["tick"])==int(a["tick"])+1
        if int(a["lanes"])!=8: continue
        yield float(a["gbps"]),min(int(a["node0"]),int(a["node1"]))/int(a["bytes"]),float(b["gbps"])

def fit(pts,features):
    # Least squares with centered features, one or two regressors.
    y=st.mean(p[2] for p in pts)
    means=[st.mean(p[k] for p in pts) for k in features]
    vectors=[[p[k]-m for p in pts] for k,m in zip(features,means)]
    target=[p[2]-y for p in pts]
    dot=lambda a,b:sum(i*j for i,j in zip(a,b))
    x=vectors[0]
    a,d=dot(x,x),dot(x,target)
    if len(vectors)==1:coef=[d/a]
    else:
        z=vectors[1]
        b,c,e=dot(x,z),dot(z,z),dot(z,target)
        det=a*c-b*b
        assert det>0
        coef=[(d*c-b*e)/det,(a*e-b*d)/det]
    return lambda p:y+sum(beta*(p[k]-m) for beta,k,m in zip(coef,features,means))

training=[p for (batch,label),rows in runs.items() if batch=="rx-phase" for p in pairs(rows)]
models=[lambda p:p[0],fit(training,[0]),fit(training,[1]),fit(training,[0,1])]
table=["# R2 收单个 8 GiB 文件的短期预测","",
       "使用 phase 的有效下载拟合。仅在另一次 confirm-nodes 批次评价。每个非边缘且八个通道都有进度的 50 ms 窗口预测下一个非边缘窗口，保留下一个窗口未满八通道的情况。各列为平均绝对误差，单位 Gbps，越小越好。分散比例取当期两节点中完成字节较少一侧的占比。后面三列均用带截距的线性回归。",
       "",f"拟合样本共 {len(training)} 个相邻窗口对。相邻窗口有时间相关性，按下载分别展示。","",
       "|测试轮次|窗口对|沿用当前速度|速度|分散比例|速度加分散比例|","|---|---:|---:|---:|---:|---:|"]
errors=[]
for (batch,label),rows in sorted(runs.items()):
    if batch!="rx-confirm-nodes":continue
    pts=list(pairs(rows))
    scores=[st.mean(abs(model(p)-p[2]) for p in pts) for model in models]
    errors.append(scores)
    table.append(f"|{label}|{len(pts)}|"+"|".join(f"{v:.3f}" for v in scores)+"|")
means=list(map(st.mean,zip(*errors)))
table.append("|各次下载等权平均|—|"+"|".join(f"{v:.3f}" for v in means)+"|")
print("Training",len(training),"equal-run MAE",means,"two vs speed",sum(x[3]<x[1] for x in errors),len(errors))
(root/"signal.md").write_text("\n".join(table)+"\n")
