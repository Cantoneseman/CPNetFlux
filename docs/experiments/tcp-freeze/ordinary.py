"""Compare only matching endpoints and ordinary tail controls."""
import csv, sys, statistics as st
from pathlib import Path
from collections import defaultdict
sys.path.insert(0, 'docs/experiments/tcp-partition')
from audit_tcp import G,M,SIZE,read,export
CUT = (SIZE*4//5//(2*M))*(2*M)

def run(raw, out):
    data, detail, pairs, summaries = [], [], [], []
    classes = defaultdict(dict)
    for row in csv.DictReader((out/'trials.csv').open()):
        tag, mode, rep = row['tag'],row['mode'],int(row['rep'])
        x = read(raw/('rx-'+tag)/row['file'])
        r = x['result']
        t = r['report']['file_timings']
        if not t or mode == 'auto': continue
        controlled = 'sync' in mode
        common = dict(tag=tag, mode=mode, dst=row['dst'], rep=rep)
        moves = {int(v[0]):v for v in r.get('group',[])}
        arm = ('ingress' if 'ingress' in mode else '') + ('group' if 'group' in mode else '') or 'prior'
        covered = 0
        for w in sorted(t, key=lambda a:a['range_id']):
            p = w['mapped_write']['page_preparation']
            assert p['planned_base_offset']==(CUT if controlled else 0)
            z = moves.get(w['range_id'])
            if z:
                assert int(z[2])==p['frame_bytes'] and abs(float(z[3])-p['ordinary_cpu'])<1e-7
            if controlled and not int(row['rejects']):
                expected = max(0,w['offset']+w['length']-max(w['offset'],CUT))
                assert expected==p['frame_bytes']
            complete = w['offset']>=CUT and controlled
            if complete:
                covered+=w['length']
            record = dict(**common, lease=w['range_id'], lane=w['channel_index'], offset=w['offset'],
                length=w['length'], complete_ordinary=int(complete), ordinary=p['frame_bytes'],
                cpu=p['ordinary_cpu'], wait=p['ordinary_wait'], wall=p['ordinary_wall'],
                n0=w['direct_node0_bytes'], n1=w['direct_node1_bytes'], other=w['direct_node_other_bytes'],
                idle0=w['idle_node0'], idle1=w['idle_node1'], home=w['receive_pool_node'],
                moves=int(z[9]) if z else 0, target=int(z[4]) if z else -1, stopped=int(z[10]) if z else 0,
                expensive=int(z[6]) if z else 0, busy=int(z[8]) if z else 0,
                checks=int(z[5]) if z else 0, hits=int(z[7]) if z else 0,
                all_handoffs=w['receive_handoffs'])
            detail.append(record)
        sample = detail[-len(t):]
        def total(k): return sum(w[k] for w in sample)
        if controlled:
            assert covered and total('ordinary')>=SIZE-CUT
        if not controlled and not int(row['rejects']):
            assert total('moves')==0 and total('checks')==0 and total('ordinary')<2*M
        node0=sum(w['n0'] for w in sample if w['complete_ordinary'])
        node1=sum(w['n1'] for w in sample if w['complete_ordinary'])
        assert node0+node1<=covered
        v=dict(**common,arm=arm,controlled=int(controlled),
            **{k:float(row[k]) for k in 'gbps cpu_gib direct_gib prep_gib faults coverage rejects free_2m oob phy re_pct rwnd_pct tail_ms'.split() if row.get(k)},
            ordinary_bytes=total('ordinary'),ordinary_gib=total('ordinary')/G,
            timed_cpu_gib=total('cpu')*G/total('ordinary') if controlled else '',
            full_tail_bytes=covered,n0_pct=100*node0/covered if covered else '',
            minority_pct=100*min(node0,node1)/covered if covered else '',
            **{k:total(k) for k in 'cpu wall wait moves busy checks expensive hits stopped all_handoffs'.split()})
        data.append(v)
        classes[tag,arm][rep]=v
    for (tag,arm), reps in sorted(classes.items()):
        values=list(reps.values())
        metric = 'gbps cpu_gib direct_gib prep_gib minority_pct cpu timed_cpu_gib wait oob phy re_pct rwnd_pct moves tail_ms'.split()
        summary=dict(tag=tag,arm=arm,n=len(values))
        for k in metric:
            available=[a[k] for a in values if a.get(k,'')!='']
            if available: summary[k]=st.median(available)
        for ref in ['prior','ingress','group']:
            if ref==arm or (tag,ref) not in classes: continue
            comp=[]
            for i,v in sorted(reps.items()):
                base=classes[tag,ref][i]
                rec=dict(tag=tag,arm=arm,ref=ref,rep=i,**{k:v[k]-base[k] for k in metric if v.get(k,'')!=''})
                pairs.append(rec)
                comp.append(rec['gbps'])
            summary['delta_'+ref]=st.median(comp)
            summary['wins_'+ref]=sum(d>0 for d in comp)
        summaries.append(summary)
        print(tag,arm,*(round(summary[k],4) if k in summary else '-' for k in ('gbps','cpu_gib','minority_pct','timed_cpu_gib','wait','moves','delta_prior','wins_prior')))
    export(out,dict(ordinary=data,by_lease=detail,impact=pairs,decision=summaries))

if __name__=='__main__':
    assert __debug__
    run(Path(sys.argv[1]),Path(sys.argv[2]))
