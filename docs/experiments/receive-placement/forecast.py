"""Replay completed ranges only. No recommendation is fed to the sender."""
from pathlib import Path
import csv
import hashlib
import statistics as st
import sys

sys.path.insert(0, 'docs/experiments/tcp-cost')
from audit_cost import read, save, M, lane_phases


def rows(folder):
    with (Path(folder)/'trials.csv').open() as f:
        return [r for r in csv.DictReader(f) if r['tag'].startswith('diag-')]


def replay(raw, samples, out):
    records, comparisons = [], []
    for row in samples:
        path=raw/('rx-'+row['tag'])/row['file']
        assert hashlib.sha256(path.read_bytes()).hexdigest()==row['sha256']
        data=read(path)
        times=data['result']['report']['file_timings']
        # Signal and scoring windows are disjoint. Each lane must still own
        # its initial lease for the entire signal window.
        trace=[dict(phase='early',tick_ms=t*50) for t in range(5,14)]
        obs=list(lane_phases(row,data,trace))
        assert len(obs)==8
        keys=dict(tag=row['tag'],mode=row['mode'],dst=row['dst'])
        point=[]
        for t in obs:
            i=t['lane']
            leases=sorted([v for v in times if v['channel_index']==i],
                          key=lambda v:v['tmpfs_time'][0]['tick'])
            first=leases[0]
            assert first['range_id']<=8 and first['tmpfs_time'][0]['tick']<5
            assert first['tmpfs_time'][-1]['tick']>=14 and t['acked']>0
            if len(leases)<2:
                continue
            second=leases[1]
            w=second['tmpfs_progress']
            assert second['length']>128*M and len(w)>=2
            assert all(sum(v[k] for k in ('node0','node1','other'))==64*M for v in w[:2])
            x=dict(**keys,lane=i,first=first['range_id'],second=second['range_id'],
                   early_gbps=t['acked']*8/450e6,
                   completed_gbps=first['length']*8e-9/first['wall_seconds'],
                   next_gbps=64*M*8e-9/(w[1]['elapsed']-w[0]['elapsed']),
                   next_whole=second['length']*8e-9/second['wall_seconds'],
                   next_start_ms=second['tmpfs_time'][0]['tick']*50,
                   next_stop_ms=second['tmpfs_time'][-1]['tick']*50)
            point.append(x)
            records.append(x)
        if len(point)!=8:
            print('no second lease for all eight lanes',row['tag'],row['mode'])
            continue
        # This is a retrospective comparison. Some long leases will still
        # be active when the first short range is issued.
        def slow(k):
            v=sorted(point,key=lambda x:x[k])
            assert v[1][k]!=v[2][k]
            return {x['lane'] for x in v[:2]}
        def gap(group,field):
            a=st.mean(x[field] for x in point if x['lane'] in group)
            b=st.mean(x[field] for x in point if x['lane'] not in group)
            return 100*(a/b-1)
        ack,done=slow('early_gbps'),slow('completed_gbps')
        def selected(group):
            return '+'.join(str(n) for n in sorted(group))
        comparisons.append(dict(**keys,ack=selected(ack),completed=selected(done),shared=len(ack&done),
            early_gap=gap(ack,'next_gbps'),completed_gap=gap(done,'next_gbps'),
            early_whole_gap=gap(ack,'next_whole'),completed_whole_gap=gap(done,'next_whole'),
            early_hits=len(ack&slow('next_gbps')),completed_hits=len(done&slow('next_gbps')),
            first_end_ms=min(v['tmpfs_time'][-1]['tick']*50 for v in times if v['range_id']<=8)))
    save(out/'signal.csv',records)
    save(out/'forecast.csv',comparisons)
    for name, subset in [('prior',[r for r in comparisons if 'place' not in r['tag']]),
                         ('current',[r for r in comparisons if 'place' in r['tag']])]:
        if not subset:
            continue
        print(name,len(subset),'shared',sum(r['shared'] for r in subset),'first-end',
              min(r['first_end_ms'] for r in subset),max(r['first_end_ms'] for r in subset))
        for k in ('early','completed'):
            print(k,'hits',sum(r[k+'_hits'] for r in subset),
                  *[(s,sum(r[k+s]<0 for r in subset),round(st.median(r[k+s] for r in subset),2))
                    for s in ('_gap','_whole_gap')])


if __name__=='__main__':
    raw, out = map(Path,sys.argv[1:3])
    out.mkdir(exist_ok=True,parents=True)
    selected=rows('docs/experiments/receive-25gb')+rows('docs/experiments/tcp-cost')
    if (out/'trials.csv').exists():
        selected.extend(rows(out))
    replay(raw, selected, out)
