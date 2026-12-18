"""Recompute 25 GB placement, controlled page transition and TCP forecasts on R1."""
from pathlib import Path
import csv
import statistics as st
import sys

from forecast import rows, replay
from audit_cost import audit, read, save, SIZE, G, M, breakdown, lane_phases, ranges

REV='21b8ab427b19b9cebec883dd5d997b17ff290907'
CUT=SIZE//5*4//(2*M)*(2*M)
TAGS=['diag-place2b','diag-place1','bare-place2','bare-place1','bare-tailplace2','diag-place2c','diag-place2d']


def observe(row,x):
    report=x['result']['report']
    times=report['file_timings']
    mode=row['mode']
    dst=row['dst']
    is_device=mode.startswith('device') and dst=='2'
    is_tail=mode.startswith(('sync','ahead'))
    ahead=mode.startswith('ahead')
    assert mode.endswith('packedsmarttaper' if dst=='1' else 'packedoverlap6stripetaper')
    out=[]
    for t,r in zip(times,ranges(row,x)):
        p=t['mapped_write']['page_preparation']
        home=t['receive_pool_node']
        hint=t['receive_device_node']
        used=int(t['receive_device_used'])
        busy=int(t['receive_device_busy'])
        stopped=int(t['receive_device_stopped'])
        assert t['receive_pool_workers']==(24 if dst=='2' else 0)
        assert used+busy+stopped<=1
        if not is_device:
            assert hint==-1 and not (used or busy or stopped)
        elif hint>=0:
            assert used+busy+stopped==1
        assert t['receive_preferred_node']==(hint if used else home)
        assert p['planned_base_offset']==(CUT if is_tail else 0)
        if not ahead:
            assert not p['ordinary_ahead']
        if is_tail:
            cap=max(0,min(CUT-t['offset'],t['length']))
            assert p['collapsed_bytes']<=cap
            if not int(row['rejects']):
                assert p['collapsed_bytes']==cap
        assert p['collapsed_bytes']+p['frame_bytes']==t['length']
        assert t['direct_node0_bytes']+t['direct_node1_bytes']+t['direct_node_other_bytes']==t['length']
        r.update(home=home,hint=hint,used=used,busy=busy,disabled=stopped,
                 changed=int(used and hint!=home),ordinary_ahead=p['ordinary_ahead'],
                 collapsed=p['collapsed_bytes'],ordinary=p['frame_bytes'],
                 ordinary_wait=p['ordinary_wait'],ordinary_cpu=p['ordinary_cpu'],
                 ordinary_wall=p['ordinary_wall'],ordinary_calls=p['frame_attempts'],
                 span=sum(w['span_s'] for w in t['tmpfs_time']),
                 read=sum(w['read_s'] for w in t['tmpfs_time']),rejects=p['failures'])
        out.append(r)
    assert len(out)==32
    if ahead:
        assert any(r['ordinary_ahead'] for r in out)
    return out


def aggregate(work):
    def sumof(name):
        return sum(r[name] for r in work)
    return dict(tag=work[0]['tag'],dst=work[0]['dst'],mode=work[0]['mode'],
                pool=work[0]['home'],hint=work[0]['hint'],
                **{k:sumof(k) for k in ('used','changed','busy','disabled','handoffs','stops','pool_wait',
                   'ordinary_ahead','ordinary_calls','ordinary_cpu','ordinary_wait','ordinary_wall',
                   'prep_cpu','prep_wait','direct_cpu','crc_cpu','span','read','rejects','seed0','seed1')},
                node0_pct=100*sumof('node0')/SIZE,coverage=100*sumof('collapsed')/SIZE,
                direct_cpu_gib=sumof('direct_cpu')*G/SIZE,changed_gib=sum(r['bytes'] for r in work if r['changed'])/G)


def windows(row,sample):
    for t in sample['result']['report']['file_timings']:
        pos=t['offset']
        last=0
        for i,w in enumerate(t['tmpfs_progress']):
            size=sum(w[k] for k in ('node0','node1','other'))
            if i and size==64*M:
                zone='before' if pos+size<=CUT else 'after' if pos>=CUT else 'edge'
                yield dict(tag=row['tag'],mode=row['mode'],dst=row['dst'],lane=t['channel_index'],
                           segment=t['range_id'],offset=pos,zone=zone,ms=(w['elapsed']-last)*1000)
            pos+=size
            last=w['elapsed']
        assert pos==t['offset']+t['length']


def by_zone(work):
    for part in ('before','edge','after'):
        def zone(r):
            if r['offset']+r['bytes']<=CUT:
                return 'before'
            return 'after' if r['offset']>=CUT else 'edge'
        s=[r for r in work if zone(r)==part]
        size=sum(r['bytes'] for r in s)
        assert size
        metrics='wall_s span read direct_cpu crc_cpu prep_cpu prep_wait ordinary_cpu ordinary_wait ordinary_wall pool_wait'.split()
        yield dict(tag=s[0]['tag'],dst=s[0]['dst'],mode=s[0]['mode'],zone=part,segments=len(s),size=size,
                   **{k:sum(r[k] for r in s) for k in ('collapsed','ordinary','ordinary_ahead','ordinary_calls','rejects')},
                   **{k+'_ms_gib':sum(r[k] for r in s)*1000*G/size for k in metrics})


def transition(row,sample,series):
    """Separate payload by absolute offset, including simultaneous pre/post delivery."""
    counts = {}
    for t in sample['result']['report']['file_timings']:
        pos=t['offset']
        for bucket in t['tmpfs_time']:
            size=sum(bucket[k] for k in ('node0','node1','other'))
            before=max(0,min(size,CUT-pos))
            key=bucket['tick']*50
            acc=counts.setdefault(key,[0,0])
            acc[0]+=before
            acc[1]+=size-before
            pos+=size
        assert pos==t['offset']+t['length']
    assert sum(v[0] for v in counts.values())==CUT
    assert sum(v[1] for v in counts.values())==SIZE-CUT
    for r in series:
        a,b=counts.get(int(r['tick_ms']),(0,0))
        assert abs(a+b-float(r['gbps'])*5e7/8)<1
        r.update(before_bytes=a,after_bytes=b,delivery='mixed' if a and b else
                 'tail' if b else 'front' if a else 'empty')
    for phase in ('front','mixed','tail','empty'):
        part=[r for r in series if r['delivery']==phase]
        if not part:
            continue
        def total(k):
            return sum(int(r[k]) for r in part)
        yield dict(tag=row['tag'],dst=row['dst'],mode=row['mode'],delivery=phase,
                   first_ms=part[0]['tick_ms'],bins=len(part),last_ms=part[-1]['tick_ms'],
                   before_bytes=total('before_bytes'),after_bytes=total('after_bytes'),
                   gbps=st.mean(float(r['gbps']) for r in part),
                   rq_mib=st.median(float(r['rq_mib']) for r in part),
                   rwnd_pct=100*total('limited_us')/max(1,total('busy_us')),
                   **{k:total(k) for k in ('oob','phy','rebytes','retrans','worker_minor')})


def compare_windows(parts):
    for tag in sorted(set(r['tag'] for r in parts)):
        local=[r for r in parts if r['tag']==tag]
        dst=local[0]['dst']
        for ctrl,trial in (('packed','device'),('sync','ahead')):
            for zone in ('before','after'):
                def subset(prefix):
                    w=[r for r in local if r['mode'].startswith(prefix) and r['zone']==zone]
                    values={r['offset']:r['ms'] for r in w}
                    assert len(values)==len(w)
                    return values
                a,b=subset(ctrl),subset(trial)
                if not (a and b):
                    continue
                assert a.keys()==b.keys()
                yield dict(tag=tag,dst=dst,control=ctrl,candidate=trial,zone=zone,n=len(a),
                           control_ms=st.median(a.values()),candidate_ms=st.median(b.values()),
                           control_total_ms=sum(a.values()),candidate_total_ms=sum(b.values()),
                           median_change=100*st.median(b[i]/a[i]-1 for i in a),
                           faster=sum(b[i]<a[i] for i in a))


def interrupted(raw, out):
    """Keep the completed SHA-checked pairs outside the full-batch analysis."""
    from audit25 import analyze
    folder=raw/'rx-diag-place2'
    assert read(folder/'start.json')==read(folder/'end.json')
    for h in ('1','2'):
        assert read(folder/f'clean{h}.json')=={'tmpfs':True}
    assert read(folder/(REV[:9]+'.json'))==(raw/(REV[:9]+'.id')).read_text()
    partial=[]
    parts=[]
    for path in sorted(folder.glob('gb25-?-?-*.json')):
        row=analyze(folder,path,[],[],[],[])
        assert row['mode'].startswith(('sync','ahead'))
        x=read(path)
        work=observe(row,x)
        stats=aggregate(work)
        partial.append(dict(row,ordinary_cpu=stats['ordinary_cpu'],ordinary_wait=stats['ordinary_wait']))
        parts.extend(windows(row,x))
    assert len(partial)==2
    save(out/'interrupted.csv',partial)
    save(out/'interrupted_windows.csv',list(compare_windows(parts)))


def run(raw,out,tags):
    audit(raw,out,tags,expected=REV)
    interrupted(raw,out)
    with (out/'ticks.csv').open() as f:
        ticks=list(csv.DictReader(f))
    work,overview,costs,lanes,parts=[],[],[],[],[]
    by_offset,zones=[],[]
    for row in rows(out):
        x=read(raw/('rx-'+row['tag'])/row['file'])
        w=observe(row,x)
        work.extend(w)
        zones.extend(by_zone(w))
        overview.append(aggregate(w))
        costs.append(breakdown(row,x))
        parts.extend(windows(row,x))
        series=[t for t in ticks if t['tag']==row['tag'] and t['file']==row['file']]
        by_offset.extend(transition(row,x,series))
        z=list(lane_phases(row,x,series))
        assert sum(v['bytes'] for v in z)==SIZE
        for field in ('rebytes','retrans','busy_us','limited_us'):
            assert sum(v[field] for v in z)==sum(int(t[field]) for t in series)
        lanes.extend(z)
    for name,values in [('ranges',work),('placement',overview),('costs',costs),
                        ('lanes',lanes),('windows',parts),('delivery',by_offset),('zones',zones),
                        ('matched',list(compare_windows(parts))),('ticks',ticks)]:
        save(out/(name+'.csv'),values)
    combined=rows('docs/experiments/receive-25gb')+rows('docs/experiments/tcp-cost')+rows(out)
    replay(raw,combined,out)
    for o in overview:
        z=[t for t in parts if t['tag']==o['tag'] and t['mode']==o['mode']]
        print(o['mode'],'node0%, switches, read/gib, ms before/after',
              round(o['node0_pct'],1),o['changed'],round(o['direct_cpu_gib'],3),
              *(round(st.median(t['ms'] for t in z if t['zone']==zone),2) for zone in ('before','after')))


if __name__=='__main__':
    run(Path(sys.argv[1]),Path(sys.argv[2]),TAGS)
