"""Validate individual threads, layouts, balance and complete single-image timing."""
import csv
import statistics as st
import sys
from pathlib import Path

def audit(path):
    with path.open() as f:
        records=list(csv.DictReader(f))
    small = path.name=='smoke.csv'
    n=1 if small else 4
    assert len(records)==n*64
    results=[]
    for mode in ['sync','direct']:
        prev=[]
        for layout in ['block','interleave','local','merge']:
            group=[]
            for i in range(n):
                g=[r for r in records if r['mode']==mode and r['layout']==layout and int(r['round'])==i]
                for k in ['thread','rank']:
                    assert sorted(int(r[k]) for r in g)==list(range(8))
                for k in ['write_s','merge_s','total_s','verify_s','pos','bytes']:
                    assert len({r[k] for r in g})==1
                x=g[0]
                assert int(x['bytes'])==(32<<20 if small else 2<<30)
                assert (float(x['merge_s'])>0)==(layout=='merge')
                assert float(x['total_s'])>=float(x['write_s'])+float(x['merge_s'])>0
                assert float(x['verify_s'])>0
                def total(k):
                    return sum(float(r[k]) for r in g)
                assert total('minor')>=int(x['bytes'])//4096 and total('write_cpu')>0
                if layout=='local':
                    assert [int(q['rank']) for q in sorted(g,key=lambda r:tuple(int(r[k]) for k in ('node','cpu','thread')))]==list(range(8))
                row=dict(mode=mode,layout=layout,rep=i,pos=int(x['pos']),node0=sum(r['node']=='0' for r in g),
                         **{k:float(x[k]) for k in ['write_s','merge_s','total_s','verify_s']},
                         **{k:total(k) for k in ['write_cpu','merge_cpu','minor','merge_minor','major']})
                group.append(row)
                results.append(row)
            if not small:
                assert sorted(x['pos'] for x in group)==list(range(n))
                for y in prev:
                    assert sum(x['pos']<z['pos'] for x,z in zip(group,y))==2
            prev.append(group)
            print(path.name,mode,layout,*[round(st.median(x[k] for x in group),5) for k in
                  ['write_s','merge_s','total_s','verify_s','write_cpu','merge_cpu','minor','major','node0']],
                  *[round(st.median((x[k]/z[k]-1)*100 for x,z in zip(group,prev[0])),2)
                    for k in ['write_s','total_s']])
    return results

if __name__=='__main__':
    assert __debug__ and len(sys.argv)>1
    for p in sys.argv[1:]:
        audit(Path(p))
