"""Rebuild the Markdown tables and main effects from audited trial rows."""
import csv
from pathlib import Path
import statistics as st
import sys


def read_csv(out, name):
    with (out / (name + '.csv')).open() as f:
        return list(csv.DictReader(f))


def short(mode):
    return mode.removeprefix('packed').removesuffix('taper').removesuffix('stripe') or 'inline'


def display(seq, precision):
    return ' / '.join(f'{x:.{precision}f}' for x in seq)


def summary(out):
    trials = read_csv(out, 'trials')
    groups = read_csv(out, 'groups')
    pairs = read_csv(out, 'pairs')
    write = []
    def table(fields):
        write.extend(['', '|' + '|'.join(fields) + '|', '|' + '|'.join(['---']+['---:']*(len(fields)-1)) + '|'])
    def add(*fields):
        write.append('|'+'|'.join(map(str, fields))+'|')
    for tag in dict.fromkeys(r['campaign'] for r in groups):
        if not tag.startswith('bare-'):
            continue
        write.extend(['', '## ' + tag])
        rows = [r for r in groups if r['campaign']==tag]
        arms = {r['mode']:sorted((x for x in trials if x['campaign']==tag and x['mode']==r['mode']),
                                 key=lambda z:int(z['rep'])) for r in rows}
        def values(m, k):
            return [float(x[k]) for x in arms[m]]
        table(['方案','四轮 Gbps','中位数','最小值','最大值','样本标准差','接收 CPU 秒/GiB','轻缺页','窗口受限 %'])
        for r in rows:
            m = r['mode']
            add(short(m), display(values(m,'gbps'),2), *(f'{float(r[k]):.2f}' for k in ('gbps','minimum','maximum','sd')),
                f"{float(r['cpu_gib']):.3f}", f"{float(r['faults']):.1f}", f"{float(r['rwnd_pct']):.2f}")
        table(['方案','整文件秒','独立 SHA 秒','合计秒','含复核 Gbps','重传段','重传字节','重传 %','各轮 OOB','OOB 总和','物理丢弃','各轮 NAPI 数'])
        for r in rows:
            m = r['mode']
            add(short(m), *(f'{float(r[k]):.3f}' for k in ('seconds','sha_s','with_sha_s','with_sha_gbps')),
                r['retrans_sum'],r['rebytes_sum'],f"{float(r['pct_all']):.6f}",display(values(m,'oob'),0),
                r['oob_sum'],r['phy_sum'],display(values(m,'napi_count'),0))
        table(['配对','逐对差 Gbps','差值中位数','中位数增幅 %','胜出','CPU 秒/GiB 差','OOB 差','相同 NAPI 数差 Gbps'])
        for m in arms:
            z=sorted([x for x in pairs if x['campaign']==tag and x['mode']==m],key=lambda x:int(x['rep']))
            if not z:
                continue
            base=z[0]['control']
            assert len(z)==4 and sum(x['order']=='AB' for x in z)==2
            d=[float(x['gbps_diff']) for x in z]
            same=[v for v,a,b in zip(d,arms[m],arms[base]) if a['napi_count']==b['napi_count']]
            change=(st.median(values(m,'gbps'))/st.median(values(base,'gbps'))-1)*100
            add(short(m)+' − '+short(base),display(d,2),f'{st.median(d):+.2f}',f'{change:+.2f}',sum(x>0 for x in d),
                display([float(x['cpu_gib_diff']) for x in z],3),display([float(x['oob_diff']) for x in z],0),
                display(same,2) or '无')
        if len(arms)==4:
            factor='overlap' if rows[0]['dst']=='2' else 'forecast'
            design={(factor in m,'flow' in m):m for m in arms}
            assert len(design)==4
            table(['因素','逐轮主效应 Gbps','中位数','CPU 秒/GiB 差','OOB 差','物理丢弃差'])
            for n,name in enumerate([factor,'flow','交互差']):
                stats=[]
                for k in ('gbps','cpu_gib','oob','phy'):
                    v=[]
                    for a,b,c,d in zip(*(values(design[key],k) for key in [(0,0),(1,0),(0,1),(1,1)])):
                        v.append(((b-a+d-c)/2,(c-a+d-b)/2,d-b-c+a)[n])
                    stats.append(v)
                add(name,display(stats[0],2),f'{st.median(stats[0]):+.2f}',display(stats[1],3),
                    display(stats[2],1),display(stats[3],1))
    return '\n'.join(write)


def render(out):
    text = """# CPNetFlux 关闭诊断的配对结果

每个方向与批次单独计算。R1 的 smart 和 R2 的 inline 为各自上轮候选。R2 所有方案保留 stripe2m。各列分别取四轮中位数，计数列按总和或逐轮列出。负的差值表示该量减少。NAPI 数相同只说明末次 ID 的不同值个数相同。

中位数增幅取两组吞吐中位数之比减一。逐轮主效应是该因素在另一因素关闭和开启时的两个组内差值的平均。交互差是开启另一因素后的增益减去关闭时的增益。每组仅四轮，结果用于描述这批数据。
"""
    (out/'results.md').write_text(text + summary(out) + '\n')


if __name__ == '__main__':
    render(Path(sys.argv[1]))
