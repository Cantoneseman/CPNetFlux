"""Reconstruct one experimental campaign per directory, without pooling diagnostics."""
import collections
import csv
from pathlib import Path
import re
import hashlib
import statistics as st
import sys

sys.path[:0] = ['docs/experiments/receive-sustain', 'docs/experiments/receive-capacity',
                'docs/experiments/receive-dispatch']
from audit import save, read
from report import merge
from analysis import lanes, strata
from timeline import join


def decisions(root, out, records):
    tag=root.name[3:]
    groups=[]
    for line in (out/(tag+'.txt')).read_text().splitlines():
        if line=='start':
            groups.append([])
        else:
            match=re.fullmatch(r'CPNETFLUX_TAIL lane=(\d+) head=(\d+) selected=(\d+)',line)
            assert match, line
            groups[-1].append(tuple(map(int,match.groups())))
    assert len(groups)==len(records)+1 and not groups[0]
    order=sorted(records,key=lambda r:(int(r['rep']),int(r['position'])))
    for row, swaps in zip(order,groups[1:]):
        m=row['mode']
        assert 'smart' in m or 'forecast' in m or not swaps
        assert len(set(s[2] for s in swaps))==len(swaps)
        if 'forecast' in m:
            assert len(set(s[0] for s in swaps))==len(swaps)<=8
        raw=read(root/row['file'])
        t=raw['result']['report']['file_timings']
        idx={z['range_id']:z['channel_index'] for z in t}
        for lane, head, chosen in swaps:
            assert 9<=head<=16 and 17<=chosen<32 and idx[chosen]==lane
        pages=[z['mapped_write']['page_preparation'] for z in t]
        def total(k):
            return sum(p[k] for p in pages)
        assert total('bypass_bytes')==total('frame_bytes')
        assert total('frame_bytes')+total('collapsed_bytes')==16<<30
        assert total('failures')==total('collapse_attempts')-total('collapsed_bytes')//(2<<20)
        assert total('feedback_samples')==(4096 if 'flow' in m else 0)
        if 'overlap' in m:
            assert total('ahead_batches')+total('inline_batches')==total('batches')
        else:
            assert total('inline_batches')==total('batches')
        if not ('bridge' in m or 'overlap' in m):
            assert total('ahead_batches')==0
        if 'bridge' in m or 'batch' in m:
            assert total('frame_attempts')<<20==total('frame_bytes')
        epoch=raw['result']['start']*1e9
        buckets=collections.Counter()
        for z in t:
            for w in z['tmpfs_time']:
                buckets[w['tick']]+=sum(w[k] for k in ('node0','node1','other'))
        first=min(((p['first_reject_ns']-epoch)*1e-6 for p in pages if p['first_reject_ns']),default=None)
        lo=min(max(w['tick'] for z in t if z['channel_index']==i for w in z['tmpfs_time']) for i in range(8))
        bound=raw['result']['seconds']*1000-max(buckets)*50
        assert bound>=0
        early=[buckets[k] for k in range(1,lo) if first is not None and (k+1)*50<=first-50-bound]
        late=[buckets[k] for k in range(1,lo) if first is not None and k*50>=first+50]
        def rate(seq):
            return st.mean(seq)*8/5e7 if seq else ''
        yield dict(campaign=tag,mode=m,rep=row['rep'],dst=row['dst'],switches=len(swaps),
                   decisions=' '.join('/'.join(map(str,s)) for s in swaps),
                   reject_ms=first,bound_ms=bound,early_ms=len(early)*50,early_gbps=rate(early),
                   late_ms=len(late)*50,late_gbps=rate(late),
                   **{k:total(k) for k in ('frame_attempts','frame_bytes','ahead_batches','ordinary_cpu',
                       'ordinary_wall','ordinary_wait','feedback_samples','feedback_frames',
                       'feedback_changes','feedback_backlog','feedback_reordered')})

def connect(root, row, data):
    obj=read(root/row["file"])
    times=obj["result"]["report"].get("file_timings", [])
    if not times:
        return
    endpoints=obj["result"]["report"]["lane_endpoints"]
    for flow in data:
        i=flow["channel"]
        part=[x for x in times if x["channel_index"]==i]
        seconds=sum(x["wall_seconds"] for x in part)
        endpoint=next(e for e in endpoints if e["channel_index"]==i and e["data_connections"])
        polls=[x for s in obj["after"][row["dst"]][2] for x in s["tcp"]
               if x["peer_port"]==endpoint["data_peer_port"] and x["local_port"]==endpoint["data_local_port"]]
        pages=[t["mapped_write"]["page_preparation"] for t in part]
        flow.update(active_gbps=flow["assigned_mib"]*(1<<20)*8e-9/seconds,
                    lease_wall_s=seconds,
                    rq_p50_mib=st.median(x["rq"] for x in polls)/(1<<20) if polls else "",
                    rq_max_mib=max(x["rq"] for x in polls)/(1<<20) if polls else "",
                    **{k:sum(p[k] for p in pages) for k in
                       ("feedback_samples","feedback_frames","feedback_reordered","feedback_backlog",
                        "cpu_seconds","prepare_seconds","wait_seconds","ordinary_wait",
                        "ordinary_cpu","ordinary_wall","frame_bytes","collapsed_bytes")})
        if "flow" not in row["mode"]:
            assert not flow["feedback_samples"]
            for k in list(flow):
                if k.startswith("feedback_"):
                    flow[k]=""

def shape(records, flows):
    """Sort multiplicities, so a triple collision differs from two pairs."""
    for r in records:
        streams=[x for x in flows if (x['campaign'],x['rep'],x['mode'])==
                 (r['campaign'],r['rep'],r['mode'])]
        ids=collections.Counter(x['napi'] for x in streams)
        assert len(streams)==8 and len(ids)==int(r['napi_count'])
        r['shape']='+'.join(map(str,sorted(ids.values(),reverse=True)))
        assert sum(x['rebytes'] for x in streams if x['sharing']>1)==int(r['shared_rebytes'])


def contrasts(records):
    """Describe only observed combinations, keeping natural queue assignments."""
    control="packedstripetaper" if records[0]["dst"]=="2" else "packedsmarttaper"
    for rep in range(4):
        rows={r["mode"]:r for r in records if int(r["rep"])==rep}
        a=rows[control]
        for name,b in sorted(rows.items()):
            if name==control:
                continue
            yield dict(campaign=a["campaign"],rep=rep,dst=a["dst"],control=control,mode=name,
                       ids_a=a["napi_count"],ids_b=b["napi_count"],same_count=int(a["napi_count"]==b["napi_count"]),
                       shape_a=a['shape'],shape_b=b['shape'],same_shape=int(a['shape']==b['shape']),
                       **{k+"_diff":float(b[k])-float(a[k]) for k in
                          ("gbps","cpu_gib","rwnd_pct","oob","phy","rebytes","shared_rebytes","faults")})


def evidence(root, records):
    """Retain direct route and counter evidence, without machine configuration dumps."""
    snapshot=read(root/'start.json')
    tag=root.name[3:]
    spec=read(root/'groups.json')
    seed=read(root/'randomization.json')['seed']
    for row in records:
        obj=read(root/row['file'])
        assert obj['label']==Path(row['file']).stem
        assert abs(float(row['gbps'])-obj['bytes']*8e-9/float(row['seconds']))<1e-6
        for h in ('1','2'):
            src='192.168.100.'+h
            dst='192.168.100.'+str(3-int(h))
            route=snapshot[h][f'ip route get {dst} from {src}'].splitlines()[0]
            assert f'{dst} from {src} dev eno17095np0' in route
            pre,post=obj['before'][h],obj['after'][h][0]
            fields=('tx_bytes','rx_bytes','rx_out_of_buffer','rx_discards_phy','rx_crc_errors_phy',
                    'tx_discards_phy','tx_errors_phy','oom_kill','pswpin','swapout')
            assert all(post[k]>=pre[k] for k in fields)
            yield dict(campaign=tag,seed=seed,direction=spec['direction'],rep=row['rep'],mode=row['mode'],
                       position=row['position'],host=h,role='rx' if h==row['dst'] else 'tx',
                       route=route.split(' uid')[0],
                       **{k:post[k]-pre[k] for k in fields},
                       config_file_sha256=hashlib.sha256((root/'start.json').read_bytes()).hexdigest())


def run(archive,out,tags):
    assert __debug__ and tags and len(tags)==len(set(tags))
    out.mkdir(exist_ok=True,parents=True)
    roots=[archive/('rx-'+tag) for tag in tags]
    merge(roots,out)
    trials=list(csv.DictReader((out/'trials.csv').open()))
    links=[]
    comparisons=[]
    info=[]
    flows=[]
    subsets=[]
    ticks=[]
    for root in roots:
        tag=root.name[3:]
        records=[r for r in trials if r['campaign']==tag]
        assert records
        spec=read(root/'groups.json')
        (_,reps,arms)=spec['groups'][0].split(':')
        assert len(records)==int(reps)*len(arms.split(','))
        for i in range(int(reps)):
            assert sorted(r['mode'] for r in records if int(r['rep'])==i)==sorted(arms.split(','))
        assert all(r['src']==('2' if spec['direction']=='reverse' else '1') for r in records)
        links.extend(evidence(root,records))
        for row in records:
            data=list(lanes(root,row))
            assert len(data)==8
            assert sum(r['rebytes'] for r in data)==int(row['rebytes'])
            assert row['build']=='1ac76ed64'
            connect(root,row,data)
            flows.extend(data)
            if tag.startswith('diag-'):
                for event in join(root,row):
                    ticks.append(dict(campaign=tag,**event))
        if not tag.startswith('bare-'):
            info.extend(decisions(root,out,records))
        else:
            arms=set(x['mode'] for x in records)
            assert len(arms) in (2,4) and len(records)==4*len(arms)
            for a in arms:
                pos=sorted(int(x['position']) for x in records if x['mode']==a)
                assert pos==sorted(list(range(1,len(arms)+1))*(4//len(arms)))
                for b in arms-{a}:
                    def positions(m):
                        return {x['rep']:int(x['position']) for x in records if x['mode']==m}
                    pa,pb=positions(a),positions(b)
                    assert set(pa)==set(pb)==set('0123')
                    assert sum(pa[k]<pb[k] for k in pa)==2
            shape(records,flows)
            comparisons.extend(contrasts(records))
            subsets.extend(dict(campaign=tag,**row) for row in strata(records))
    keys=tuple(dict.fromkeys(k for row in flows for k in row))
    save(out/'flows.csv',[{k:r.get(k,'') for k in keys} for r in flows])
    save(out/'network.csv',links)
    if comparisons:
        save(out/'matched.csv',comparisons)
    if subsets:
        save(out/'strata.csv',subsets)
    if ticks:
        save(out/'ticks.csv',ticks)
    if info:
        save(out/'mechanisms.csv',info)
    print('Verified',len(flows),'flows,',len(info),'timed trials and',len(ticks),'time buckets')


if __name__=='__main__':
    run(Path(sys.argv[1]),Path(sys.argv[2]),sys.argv[3:])
