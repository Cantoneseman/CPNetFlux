"""Audit 25 GB TCP costs from R1. Run from the project root with Python -B."""
import collections
import csv
import statistics as st
import hashlib
from pathlib import Path
import sys

sys.path.insert(0, 'docs/experiments/receive-25gb')
from audit25 import main as audit, read, save, SIZE, G, M

REV = '318e59d22b26f92d13d4a95e4fd7a877ffd7ae5d'
TAGS = ['diag-cost2', 'diag-cost1', 'bare-cost2', 'bare-cost1']
MODES = {'1': 'packedsmarttaper', '2': 'packedoverlap6stripetaper'}


def breakdown(row, sample):
    obs = [r['receiver_cpu_observation'] for r in sample['result']['report']['file_timings']]
    assert len(obs) == 32
    for r, t in zip(obs, sample['result']['report']['file_timings']):
        n = (t['length'] + 262143) // 262144
        assert n == r['crc_calls'] == r['state_calls']
        assert r['socket_read_calls'] == n+1 and r['crc_bytes'] == t['length']
        assert r['data_scatter_bytes'] == t['length'] + 4*n
        assert r['header_recv_bytes'] + r['next_bytes'] == 64*(n+1)
        assert r['data_scatter_calls'] == n+r['data_short']+r['data_eintr']
        assert r['header_recv_calls'] == n+1-r['next_full']+r['header_short']+r['header_eintr']
        assert r['next_full'] + r['next_partial'] <= n-1
        extra = r['next_bytes'] - 64*r['next_full']
        assert r['next_partial'] <= extra <= 63*r['next_partial']
        assert abs(sum(r[k+'_cpu_seconds'] for k in ('header','direct','buffered')) -
                   r['socket_read_cpu_seconds']) < 1e-8
        if not row['mode'].startswith('peek'):
            assert not r['next_bytes']
    def total(k):
        return sum(r[k] for r in obs)
    assert total('crc_calls') == 95368
    fields = ('crc_calls socket_read_calls header_recv_calls header_recv_bytes header_short header_eintr '
              'data_scatter_calls data_scatter_bytes data_short data_eintr next_full next_partial next_bytes '
              'socket_read_cpu_seconds header_cpu_seconds direct_cpu_seconds buffered_cpu_seconds '
              'crc_cpu_seconds state_cpu_seconds lease_cpu_seconds').split()
    return dict(tag=row['tag'], dst=row['dst'], mode=row['mode'],
                **{k:total(k) for k in fields},
                syscalls=total('header_recv_calls')+total('data_scatter_calls'),
                header_cpu_gib=total('header_cpu_seconds')*G/SIZE,
                direct_cpu_gib=total('direct_cpu_seconds')*G/SIZE,
                calls_per_frame=total('data_scatter_calls')/total('crc_calls'),
                full_pct=100*total('next_full')/(total('crc_calls')-len(obs)))


def lane_phases(row, sample, trace):
    """Join on the exact port pair. Never infer a flow from its last NAPI id."""
    src, dst = row['src'], row['dst']
    report = sample['result']['report']
    times = report['file_timings']
    epoch = times[0]['tmpfs_origin_ns']
    endpoints = [x for x in report['lane_endpoints'] if x['data_connections']]
    ids = collections.Counter(x['tcp_last_incoming_napi_id'] for x in endpoints)
    offset = sample['sync'][1]
    def streams(h):
        result = []
        last = {}
        for ev in sample['after'][h][2]:
            at = ((ev['at'] + ev['until'])/2 - epoch + (int(dst)-int(h))*offset)/1e6
            current = {}
            for x in ev['tcp']:
                pair = (x['local_port'], x['peer_port'])
                key = pair if h == dst else pair[::-1]
                if key in last:
                    assert last[key]['socket_cookie'] == x['socket_cookie']
                current[key] = last[key] = x
            result.append((at, last.copy(), current))
        return result
    send, recv = streams(src), streams(dst)
    def near(series, ms):
        return min(series, key=lambda e: abs(e[0]-ms))
    for ep in sorted(endpoints, key=lambda x: x['channel_index']):
        key = ep['data_local_port'], ep['data_peer_port']
        j = ep['channel_index']
        napi = ep['tcp_last_incoming_napi_id']
        local = [t for t in times if t['channel_index'] == j]
        windows = [w for t in local for w in t['tmpfs_time']]
        for phase in dict.fromkeys(x['phase'] for x in trace):
            ticks = [int(x['tick_ms']) for x in trace if x['phase'] == phase]
            lo, hi = min(ticks), max(ticks)+50
            bins = [w for w in windows if lo <= w['tick']*50 < hi]
            def total(k):
                return sum(w[k] for w in bins)
            data = sum(total(k) for k in ('node0', 'node1', 'other'))
            a, b = (near(send, ms)[1].get(key, {}) for ms in (lo,hi))
            def delta(k):
                return b.get(k,0)-a.get(k,0)
            tx = [v[key] for at, _, v in send if lo<=at<hi and key in v]
            rx = [v[key] for at, _, v in recv if lo<=at<hi and key in v]
            busy = delta('busy_time_us')
            def med(values, k, scale=1):
                return st.median(v[k] for v in values)/scale if values else ''
            yield dict(tag=row['tag'],dst=dst,mode=row['mode'],lane=j,phase=phase,
                       napi=napi,sharing=ids[napi] if napi else '',ms=hi-lo,
                       active_ticks=len({w['tick'] for w in bins}),bytes=data,
                       gbps=data*8e-6/(hi-lo),span_s=total('span_s'),read_s=total('read_s'),
                       crc_s=total('crc_s'),minor=total('minor'),node0=total('node0'),node1=total('node1'),
                       acked=delta('bytes_acked'),rebytes=delta('bytes_retrans'),retrans=delta('retrans_total'),
                       limited_us=delta('rwnd_limited_us'),busy_us=busy,
                       rwnd_pct=100*delta('rwnd_limited_us')/busy if busy else '',
                       rq_mib=med(rx,'rq',M),rtt_us=med(tx,'rtt_us'),not_sent_mib=med(tx,'notsent_bytes',M),
                       cwnd=med(tx,'snd_cwnd'),rcv_wnd_mib=med(rx,'rcv_wnd',M),ntx=len(tx),nrx=len(rx))


def ranges(row,sample):
    for t in sample['result']['report']['file_timings']:
        n=t['length']
        c=t['receiver_cpu_observation']
        p=t['mapped_write']['page_preparation']
        yield dict(tag=row['tag'],mode=row['mode'],dst=row['dst'],lane=t['channel_index'],
                   segment=t['range_id'],offset=t['offset'],bytes=n,
                   start_bin=t['tmpfs_time'][0]['tick'],end_bin=t['tmpfs_time'][-1]['tick'],
                   wall_s=t['wall_seconds'],preferred=t['receive_preferred_node'],
                   node0=t['direct_node0_bytes'],node1=t['direct_node1_bytes'],
                   seed0=p['node0_samples'],seed1=p['node1_samples'],stops=t['receive_handoff_locality_stop_events'],
                   handoffs=t['receive_handoffs'],pool_wait=t['receive_pool_wait_seconds'],
                   prep_cpu=p['cpu_seconds'],prep_wait=p['wait_seconds'],direct_cpu=c['direct_cpu_seconds'],
                   crc_cpu=c['crc_cpu_seconds'],data_short=c['data_short'],header_cpu=c['header_cpu_seconds'],
                   header_calls=c['header_recv_calls'],data_calls=c['data_scatter_calls'],
                   full=c['next_full'],partial=c['next_partial'],extra=c['next_bytes'])


def predict(rows, raw, out):
    """Separate signal and evaluation while all 8 lanes are in the first long lease."""
    future, ranking = [], []
    for row in rows:
        if not row['tag'].startswith('diag-'):
            continue
        path=raw/('rx-'+row['tag'])/row['file']
        assert hashlib.sha256(path.read_bytes()).hexdigest()==row['sha256']
        sample=read(path)
        times=sample['result']['report']['file_timings']
        first=[t for t in times if t['range_id']<=8]
        assert len(first)==8 and len({t['channel_index'] for t in first})==8
        assert all(t['tmpfs_time'][0]['tick']<5 and t['tmpfs_time'][-1]['tick']>=22 for t in first)
        # Leave a 100 ms gap for 50 ms bucket quantization and snapshot skew.
        trace=[dict(tick_ms=k*50,phase='signal' if k<14 else 'future')
               for k in [*range(5,14),*range(16,22)]]
        parts=list(lane_phases(row,sample,trace))
        old=sorted([r for r in parts if r['phase']=='signal'],key=lambda x:x['lane'])
        new=sorted([r for r in parts if r['phase']=='future'],key=lambda x:x['lane'])
        def loss(r):
            return r['rebytes']*100/max(1,r['acked'])
        assert len(old)==len(new)==8
        for i,r in enumerate(old):
            assert r['lane']==i==new[i]['lane'] and r['acked'] and new[i]['acked']
            future.append(dict(tag=r['tag'],mode=r['mode'],dst=r['dst'],lane=i,sharing=r['sharing'],
                               gbps=r['gbps'],acked=r['acked'],loss_pct=loss(r),rebytes=r['rebytes'],rwnd_pct=r['rwnd_pct'],
                               rq_mib=r['rq_mib'],rtt_us=r['rtt_us'],span_ms=r['span_s']*1000,
                               next_gbps=new[i]['gbps'],next_rebytes=new[i]['rebytes'],
                               next_loss_pct=loss(new[i])))
        # Each second lease contains at least two full windows even if a
        # short tail was issued. Exclude startup and the partial final window.
        second=[]
        for j in range(8):
            lane=sorted((t for t in times if t['channel_index']==j),
                        key=lambda t:t['tmpfs_time'][0]['tick'])
            assert len(lane)>=2 and lane[0]['range_id']<=8
            t=lane[1]
            assert t['length']>128*M
            w=t['tmpfs_progress']
            assert all(sum(x[k] for k in ('node0','node1','other'))==64*M for x in w[:2])
            speed=64*M*8e-9/(w[1]['elapsed']-w[0]['elapsed'])
            second.append(speed)
            future[-8+j].update(second_range=t['range_id'],second_gbps=speed)
        signals={'low_service':[r['gbps'] for r in old], 'low_acked':[r['acked'] for r in old],
                 'high_retrans':[-loss(r) for r in old],
                 'low_rwnd':[r['rwnd_pct'] for r in old], 'high_rq':[-r['rq_mib'] for r in old],
                 'high_span':[-r['span_s']/r['bytes'] for r in old]}
        for signal,values in signals.items():
            cut=sorted(values)[1]
            # Do not assign ties by lane id.
            if sorted(values)[2]==cut:
                continue
            group=[n for i,n in enumerate(new) if values[i]<=cut]
            other=[n for i,n in enumerate(new) if values[i]>cut]
            def rate(g):
                return st.mean(r['gbps'] for r in g)
            def ratio(g):
                return 100*sum(r['rebytes'] for r in g)/sum(r['acked'] for r in g)
            def second_rate(g):
                return st.mean(second[r['lane']] for r in g)
            ranking.append(dict(tag=row['tag'],mode=row['mode'],dst=row['dst'],signal=signal,
                                selected=','.join(str(r['lane']) for r in group),
                                selected_gbps=rate(group),others_gbps=rate(other),
                                next_rate_diff_pct=100*(rate(group)/rate(other)-1),
                                second_diff_pct=100*(second_rate(group)/second_rate(other)-1),
                                selected_loss_pct=ratio(group),others_loss_pct=ratio(other)))
    save(out/'predict.csv',future)
    save(out/'ranks.csv',ranking)


def matched_offsets(rows, raw, out):
    """Match complete 64 MiB windows from previous and current controls by byte offset."""
    samples=[]
    for dst,mode in MODES.items():
        def pick(name):
            row,=[r for r in rows if r['mode']==mode and r['tag']==name+dst]
            path=raw/('rx-'+row['tag'])/row['file']
            assert hashlib.sha256(path.read_bytes()).hexdigest()==row['sha256']
            data=read(path)
            return {r['range_id']:r for r in data['result']['report']['file_timings']}
        old,new=pick('diag-gb25b'),pick('diag-cost')
        for i,t in old.items():
            u=new[i]
            assert (t['offset'],t['length'])==(u['offset'],u['length'])
            assert len(t['tmpfs_progress'])==len(u['tmpfs_progress'])
            # These two candidates stop attempting large pages after a rejected extent.
            def covered(r):
                pages=r['mapped_write']['page_preparation']
                assert pages['probe_starts']==0 and pages['collapsed_bytes']+pages['frame_bytes']==r['length']
                return pages['collapsed_bytes']
            start=0
            for j,(a,b) in enumerate(zip(t['tmpfs_progress'],u['tmpfs_progress'])):
                size=sum(a[k] for k in ('node0','node1','other'))
                assert size==sum(b[k] for k in ('node0','node1','other'))
                if j and size==64*M and start+size<=covered(u):
                    part='large' if start+size<=covered(t) else 'ordinary' if start>=covered(t) else 'mixed'
                    def elapsed(r):
                        return 1000*(r['tmpfs_progress'][j]['elapsed']-r['tmpfs_progress'][j-1]['elapsed'])
                    samples.append(dict(dst=dst,mode=mode,segment=i,offset=t['offset']+start,
                                        old_pages=part,old_ms=elapsed(t),now_ms=elapsed(u),
                                        old_lane=t['channel_index'],now_lane=u['channel_index'],
                                        old_node0=a['node0'],now_node0=b['node0']))
                start+=size
            assert start==t['length']
    save(out/'offsets.csv',samples)


def sharing_stats(rows):
    for dst in ('1','2'):
        flows=[r for r in rows if r['dst']==dst and r['tag'].startswith('bare-')]
        if not flows:
            continue
        assert len(flows)==64 and all(int(r['napi']) for r in flows)
        for shared in (False,True):
            part=[r for r in flows if (int(r['sharing'])>1)==shared]
            if not part:
                continue
            def share(k):
                return 100*sum(int(r[k]) for r in part)/sum(int(r[k]) for r in flows)
            yield dict(dst=dst,shared=int(shared),count=len(part),acked_pct=share('acked'),
                       rebytes_pct=share('rebytes'),median_rwnd_pct=st.median(float(r['rwnd_pct']) for r in part))


def run(raw, out, tags):
    audit(raw, out, tags, expected=REV)
    def rows(k):
        with (out/(k+'.csv')).open() as f:
            return list(csv.DictReader(f))
    ticks = rows('ticks')
    costs, lanes, work = [], [], []
    for row in rows('trials'):
        assert row['mode'].removeprefix('peek') == MODES[row['dst']]
        if not row['tag'].startswith('diag-'):
            continue
        sample = read(raw/('rx-'+row['tag'])/row['file'])
        costs.append(breakdown(row, sample))
        work.extend(ranges(row,sample))
        trace = [r for r in ticks if r['tag']==row['tag'] and r['file']==row['file']]
        local = list(lane_phases(row, sample, trace))
        assert sum(r['bytes'] for r in local)==SIZE
        for k in ('rebytes','retrans','busy_us','limited_us'):
            assert sum(r[k] for r in local)==sum(int(r[k]) for r in trace)
        lanes.extend(local)
    save(out/'costs.csv',costs)
    save(out/'lanes.csv',lanes)
    save(out/'ranges.csv',work)
    with open('docs/experiments/receive-25gb/trials.csv') as old:
        combined = [*csv.DictReader(old), *rows('trials')]
    predict(combined, raw, out)
    matched_offsets(combined, raw, out)
    strata = list(sharing_stats(rows('flows')))
    if strata:
        save(out/'sharing.csv',strata)


if __name__ == '__main__':
    run(Path(sys.argv[1]), Path(sys.argv[2]), TAGS)
