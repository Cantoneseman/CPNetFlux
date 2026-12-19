"""Materialize the paired series from audited raw evidence, never pool diagnostic runs."""
import csv,sys
from pathlib import Path
import statistics as st
p=Path(sys.argv[1])
rows=list(csv.DictReader((p/'paired_summary.csv').open()))
trials=list(csv.DictReader((p/'trials.csv').open()))
names={'auto':'auto','prior':'原候选','joint':'组合','blend':'混合控制','place':'本地偏好','reserve':'有预算偏好','ack':'交付调度','drain':'短读处理'}
def fmt(x,n=2):
    return f'{float(x):.{n}f}' if x!='' else '—'
for tag in sorted(set(r['tag'] for r in rows)):
    print('### R'+tag[-1]+' 接收 · '+tag+'\n')
    data=sorted([r for r in rows if r['tag']==tag],key=lambda r:list(names).index(r['arm']))
    print('|方案|四轮 Gbps|中位数|样本标准差|逐对差值|配对差中位|胜次|')
    print('|---|---|---:|---:|---|---:|---:|')
    for r in data:
        values=lambda k:' / '.join(fmt(r[k+str(i)]) for i in range(1,5)) if r.get(k+'1') else '—'
        print('|'+ '|'.join([names[r['arm']],values('r'),fmt(r['median']),fmt(r['sd']),values('d'),fmt(r['paired']),r['wins'] or '—'])+'|')
    print('\n|方案|进程 CPU 秒/GiB|轻缺页|覆盖 %|失败合计|rwnd %|OOB 合计|物理丢弃|重传字节 %|SHA 秒|含复读 Gbps|')
    print('|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|')
    for r in data:
        print('|'+'|'.join([names[r['arm']],fmt(r['cpu_gib'],3),fmt(r['faults'],0),fmt(r['coverage'],3),r['rejects'],fmt(r['rwnd_pct']),r['oob'],r['phy'],fmt(r['retrans_pct'],5),fmt(r['sha_s']),fmt(r['with_sha_gbps'])])+'|')
    print('\n|独立诊断|整文件|首秒|次秒|最快 250 ms|连续 ≥90 时长 ms|末帧差 ms|载荷 CPU 秒/GiB|大页准备 CPU 秒/GiB|覆盖 %|')
    print('|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|')
    for r in data:
        for v in trials:
            if v['tag']==tag.replace('bare','diag') and v['mode']==r['mode']:
                print('|'+'|'.join([names[r['arm']]]+[fmt(v[k],n) for k,n in [('gbps',2),('early1',2),('second1',2),('peak250',2),('longest_ms',0),('tail_ms',0),('direct_gib',3),('prep_gib',3),('coverage',3)]])+'|')
    print()
