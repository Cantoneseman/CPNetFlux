"""Reconstruct frame-completion buckets from the receiver's common epoch."""
import sys,json,csv,statistics as st,collections
from pathlib import Path
G=1<<30
def tail(p):
    raw=json.loads(p.read_text())
    r=raw['result']
    ts=r['report']['file_timings']
    bins=collections.defaultdict(lambda:[0]*8)
    last=[-1]*8
    for z in ts:
        assert not z['tmpfs_time_overflow'] and z['tmpfs_tick_ms']==50
        for w in z['tmpfs_time']:
            k=w['tick']
            j=z['channel_index']
            bins[k][j]+=sum(w[a]for a in ('node0','node1','other'))
            last[j]=max(last[j],k)
    def amount(a,b):return sum(sum(bins[k]) for k in range(a,b))
    lo,hi=min(last),max(last)
    assert amount(0,hi+1)==16*G and lo>0
    cpu=r['client']['ru_utime']+r['client']['ru_stime']
    pg=[z['mapped_write']['page_preparation'] for z in ts]
    win=max(0,hi-lo-1)
    bulk=amount(0,lo)/lo/.05
    left=amount(lo+1,hi+1)
    return dict(file=p.name,gbps=raw['gbps'],cpu_share=100*sum(z['cpu_seconds'] for z in pg)/cpu,
       coverage=sum(z['collapsed_bytes']for z in pg)*100/(16*G),first1500=amount(0,30)*8/1.5e9,
       first_end_ms=lo*50,last_end_ms=hi*50,gap_ms=(hi-lo)*50,remaining_gib=left/G,
       interior_gbps=amount(lo+1,hi)*8/5e7/win if win else 0,
       early_active=st.mean(sum(x>0 for x in bins[k]) for k in range(0,lo)),
       tail_active=st.mean(sum(x>0 for x in bins[k]) for k in range(lo+1,hi)) if win else 0,
       modeled_ms=(win*.05-amount(lo+1,hi)/bulk)*1000,
       modeled_gbps=16*G*8e-9/(r['seconds']-win*.05+amount(lo+1,hi)/bulk),
       last_ticks=' '.join(map(str,last)))
if __name__=='__main__':
    rows=[tail(Path(p)) for p in sys.argv[1:]]
    w=csv.DictWriter(sys.stdout,fieldnames=rows[0],lineterminator='\n')
    w.writeheader()
    w.writerows(rows)
    print('medians',*[f'{k}={st.median(r[k] for r in rows):.3f}' for k,v in rows[0].items() if not isinstance(v,str)],file=sys.stderr)
