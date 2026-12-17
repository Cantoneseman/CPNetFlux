"""Compare corresponding 64 MiB file offsets. Classify by prepared prefix only on fully accounted, sequential ranges."""
from pathlib import Path
import json,sys,statistics as st,csv
if not __debug__:raise RuntimeError('checks require Python without -O')
root=Path(sys.argv[1]).resolve() if Path(sys.argv[1]).is_absolute() else Path(__file__).resolve().parent/'artifacts'/sys.argv[1]
W=64<<20
pairs=[]
def read(s,i,k):
    p=root/f'double-{s}-{i}-{k}.json'
    if not p.exists():return None
    r=json.loads(p.read_text())
    if 'target' not in r:return None
    out={}
    for t in r['result']['report']['file_timings']:
        m=t['mapped_write'];j=m['page_preparation'];prefix=j['collapsed_bytes']
        assert (j['bypass_bytes']+prefix==m['direct_received_bytes'] if k=='folio' else prefix==0)
        assert len(t['tmpfs_progress'])*W==m['direct_received_bytes']
        assert not t['tmpfs_time_overflow'] and t['tmpfs_tick_ms']==50
        assert t['offset']%W==0
        el=0.
        for q,w in enumerate(t['tmpfs_progress']):
            at=t['offset']+W*q
            assert at not in out
            assert w['node0']+w['node1']+w['other']==W
            flag='prepared' if (q+1)*W<=prefix else 'direct' if q*W>=prefix else 'edge'
            dt=(w['elapsed']-el)*1000
            assert dt>0
            el=w['elapsed']
            out[at]=dict(ms=dt,flag=flag,channel=t['channel_index'],first=q==0,node0=w['node0']/W)
    assert set(out)==set(range(0,16<<30,W))
    return out
for s in (1,2):
    for i in range(6):
        a,b=read(s,i,'auto'),read(s,i,'folio')
        if not a or not b:continue
        for off,x in sorted(a.items()):
            y=b[off]
            pairs.append(dict(src=s,rep=i,offset=off,flag=y['flag'],first=x['first'],base_ms=x['ms'],trial_ms=y['ms'],
                base_lane=x['channel'],trial_lane=y['channel'],base_n0=x['node0'],trial_n0=y['node0']))
groups=[]
for s in (1,2):
    for flag in ['prepared','direct','edge']:
        subset=[r for r in pairs if r['src']==s and r['flag']==flag and not r['first']]
        if not subset:continue
        # Compute a median within each transfer, so one long prefix is not many independent trials.
        data=[]
        for i in range(6):
            rows=[r for r in subset if r['rep']==i]
            if not rows:continue
            a,b=[st.median(r[k] for r in rows) for k in ('base_ms','trial_ms')]
            data.append((a,b,100*(b/a-1)))
            groups.append(dict(src=s,rep=i,flag=flag,count=len(rows),base_ms=a,trial_ms=b,delta_pct=100*(b/a-1)))
        print('source',s,flag,'count',len(subset),'pairs',len(data),'median_ms_delta_pct',
              [round(st.median(z),3) for z in zip(*data)],'per_pair_pct',[round(z[2],1) for z in data])
if '--partial' not in sys.argv:
    assert len(pairs)==12*256
    with (root/'windows.csv').open('w') as f:
        w=csv.DictWriter(f,fieldnames=pairs[0].keys())
        w.writeheader()
        w.writerows(pairs)

    with (root/'window_groups.csv').open('w') as f:
        w=csv.DictWriter(f,fieldnames=groups[0].keys(),lineterminator='\n')
        w.writeheader()
        w.writerows(groups)
