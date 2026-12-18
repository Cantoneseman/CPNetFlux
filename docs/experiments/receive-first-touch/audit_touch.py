"""Reproduce CPNetFlux TCP first-touch trials from the R1 archive."""
from pathlib import Path
import csv
import statistics as st
import sys

sys.path.insert(0, 'docs/experiments/receive-placement')
from audit_placement import (audit, read, save, SIZE, G, CUT, breakdown, lane_phases,
                             ranges, by_zone, transition, windows, rows)

REV = 'fd424cc0a83ac6b5746cfce0e217ee242e2428f2'
TAGS = ['diag-touch2', 'diag-touch1', 'bare-touch2', 'bare-touch1']


def classify(mode):
    return mode.split('packed')[0] or 'natural'


def verify(row, sample):
    times = sample['result']['report']['file_timings']
    mode = row['mode']
    strategy = classify(mode)
    tail = strategy != 'natural'
    assert mode.endswith('packedsmarttaper' if row['dst']=='1' else 'packedoverlap6stripetaper')
    assert strategy in ('natural', 'sync', 'probe', 'demand')
    assert len(times) == 32
    segments = []
    for t, r in zip(times, ranges(row, sample)):
        p = t['mapped_write']['page_preparation']
        n = t['length']
        assert p['planned_base_offset'] == (CUT if tail else 0)
        assert not p['ordinary_ahead'] and not p['frame_failures']
        assert p['collapsed_bytes'] + p['bypass_bytes'] == n
        assert p['frame_bytes'] + p['demand_bytes'] == p['bypass_bytes']
        if strategy == 'demand':
            assert not any(p[k] for k in ('frame_attempts','ordinary_cpu','ordinary_wait','ordinary_wall'))
        else:
            assert not p['demand_bytes']
        if tail:
            cap = max(0, min(n, CUT-t['offset']))
            assert p['collapsed_bytes'] <= cap
            if not int(row['rejects']):
                assert p['collapsed_bytes'] == cap
        idle = t['idle_node0']+t['idle_node1']+t['idle_other']
        assert t['receive_pool_workers'] == (0 if row['dst']=='1' else 24)
        if row['dst']=='2':
            assert 1 <= idle <= 24
            if t['idle_chosen'] in (0,1):
                assert t['idle_node'+str(t['idle_chosen'])] >= 1
        else:
            assert not idle and t['idle_chosen']==-1
        assert not t['receive_device_used'] and t['receive_device_node']==-1
        assert t['receive_pool_node']==r['preferred']
        assert r['node0']+r['node1']+t['direct_node_other_bytes']==n
        assert p['limited_peak']<=6 and p['ordinary_peak']<=8
        assert p['limited_frames']<=p['frame_attempts']
        if strategy!='probe':
            assert not any(p[k] for k in ('limited_peak','limited_frames','probe_transitions','probe_exit'))
        r.update(collapsed=p['collapsed_bytes'], ordinary=p['bypass_bytes'], demand=p['demand_bytes'],
                 ordinary_ahead=p['ordinary_ahead'], ordinary_calls=p['frame_attempts'],
                 ordinary_cpu=p['ordinary_cpu'], ordinary_wait=p['ordinary_wait'],
                 ordinary_wall=p['ordinary_wall'], rejects=p['failures'],
                 span=sum(w['span_s'] for w in t['tmpfs_time']),
                 read=sum(w['read_s'] for w in t['tmpfs_time']),
                 minor=sum(w['minor'] for w in t['tmpfs_time']),
                 idle0=t['idle_node0'], idle1=t['idle_node1'], idle_other=t['idle_other'],
                 chosen=t['idle_chosen'], node_changes=t['execution_node_changes'],
                 **{k:p[k] for k in ('ordinary_peak','limited_peak','limited_frames',
                                      'probe_transitions','probe_exit')})
        segments.append(r)
    if strategy=='probe':
        assert sum(r['probe_transitions'] for r in segments) in (1,2)
        assert sum(bool(r['probe_exit']) for r in segments)<=1
    return segments


def summary(s, zone):
    def total(k):
        return sum(r[k] for r in s)
    size = total('bytes')
    x = dict(tag=s[0]['tag'], dst=s[0]['dst'], mode=s[0]['mode'], zone=zone, bytes=size,
             pool=s[0]['preferred'], idle0_min=min(r['idle0'] for r in s),
             idle0_med=st.median(r['idle0'] for r in s), idle1_med=st.median(r['idle1'] for r in s),
             chosen0=sum(r['chosen']==0 for r in s), node0_pct=100*total('node0')/size,
             changes=total('node_changes'), handoffs=total('handoffs'), stops=total('stops'),
             worker_minor=total('minor'), ordinary_peak=max(r['ordinary_peak'] for r in s),
             limited_peak=max(r['limited_peak'] for r in s),
             **{k:total(k) for k in ('ordinary','demand','ordinary_calls','limited_frames',
                                     'probe_transitions','probe_exit','rejects')})
    for key in ('span','read','wall_s','direct_cpu','crc_cpu','ordinary_cpu','ordinary_wall',
                'ordinary_wait','prep_cpu','prep_wait','pool_wait'):
        x[key+'_ms_gib'] = total(key)*1000*G/size
    x['span_read_ms_gib'] = x['span_ms_gib']+x['read_ms_gib']
    return x


def matched(parts):
    for tag in sorted(set(r['tag'] for r in parts)):
        for zone in ('before','after'):
            def subset(name):
                data = [r for r in parts if r['tag']==tag and r['zone']==zone and classify(r['mode'])==name]
                block = {r['offset']:r['ms'] for r in data}
                assert block and len(block)==len(data)
                return block
            a = subset('sync')
            for name in ('natural','demand','probe'):
                b = subset(name)
                assert a.keys()==b.keys()
                yield dict(tag=tag,zone=zone,trial=name,count=len(a),sync_ms=st.median(a.values()),
                           trial_ms=st.median(b.values()),faster=sum(b[i]<a[i] for i in a),
                           median_change=100*st.median(b[i]/a[i]-1 for i in a))


def placement(work):
    for mode in sorted({x['mode'] for x in work if x['dst']=='2'}):
        rows2=[r for r in work if r['mode']==mode and r['dst']=='2']
        for group in ('all','before','after'):
            part=[r for r in rows2 if group=='all' or
                  (group=='before' and r['offset']+r['bytes']<=CUT) or
                  (group=='after' and r['offset']>=CUT)]
            for available in (0,1):
                s=[r for r in part if int(r['idle0']>0)==available]
                if not s:
                    continue
                def total(k):
                    return sum(r[k] for r in s)
                n=total('bytes')
                yield dict(mode=mode,zone=group,idle0_available=available,leases=len(s),
                           from0=sum(r['chosen']==0 for r in s),bytes=n,node0=total('node0'),
                           node0_pct=100*total('node0')/n,
                           direct_cpu_gib=total('direct_cpu')*G/n,
                           lane_ms_gib=total('wall_s')*1000*G/n,
                           changes=total('node_changes'),handoffs=total('handoffs'),
                           stops=total('stops'))


def inside_leases(row, sample, records):
    """Omit both boundary buckets. Compare counters only across this lease's interior."""
    if row['dst']!='2':
        return
    for r in records:
        a, b = r['start_bin']+1, r['end_bin']
        if b<=a:
            continue
        zone = 'after' if r['offset']>=CUT else 'before' if r['offset']+r['bytes']<=CUT else 'edge'
        trace=[dict(phase='inside', tick_ms=50*t) for t in range(a,b)]
        c=next(x for x in lane_phases(row,sample,trace) if x['lane']==r['lane'])
        assert 0<c['bytes']<=r['bytes'] and c['rebytes']>=0
        yield dict(**c,segment=r['segment'],zone=zone,idle0=int(r['idle0']>0),
                   first_ms=a*50,until_ms=b*50)


def run(raw, out, tags=TAGS):
    audit(raw, out, tags, expected=REV)
    with (out/'ticks.csv').open() as f:
        ticks = list(csv.DictReader(f))
    interiors=[]
    work, overview, costs, lanes, parts, delivery, zones = [], [], [], [], [], [], []
    for row in rows(out):
        sample = read(raw/('rx-'+row['tag'])/row['file'])
        s = verify(row, sample)
        work.extend(s)
        interiors.extend(inside_leases(row,sample,s))
        zones.extend(by_zone(s))
        for name, part in [('all',s), ('before',[r for r in s if r['offset']+r['bytes']<=CUT]),
                           ('after',[r for r in s if r['offset']>=CUT])]:
            overview.append(summary(part,name))
        costs.append(breakdown(row,sample))
        parts.extend(windows(row,sample))
        series = [t for t in ticks if t['tag']==row['tag'] and t['file']==row['file']]
        delivery.extend(transition(row,sample,series))
        z = list(lane_phases(row,sample,series))
        assert sum(v['bytes'] for v in z)==SIZE
        for field in ('rebytes','retrans','busy_us','limited_us'):
            assert sum(v[field] for v in z)==sum(int(t[field]) for t in series)
        lanes.extend(z)
    for name, data in [('ranges',work),('summary',overview),('costs',costs),('lanes',lanes),
                       ('windows',parts),('delivery',delivery),('zones',zones),
                       ('matched',list(matched(parts))),('ticks',ticks),('idle',list(placement(work))),('interiors',interiors)]:
        if data:
            save(out/(name+'.csv'),data)
    for x in overview:
        if x['zone']=='all':
            print(x['mode'],x['limited_frames'],x['probe_exit'],round(x['node0_pct'],2),x['changes'])


if __name__=='__main__':
    run(Path(sys.argv[1]),Path(sys.argv[2]))
