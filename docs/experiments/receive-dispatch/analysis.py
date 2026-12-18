"""Reconcile range decisions and checkpoint cost. Run from repository root."""
import ast
import collections
import csv
from pathlib import Path
import re
import statistics as st
import sys

sys.path.insert(0, 'docs/experiments/receive-sustain')
from audit import save, read


def timing(root, sender):
    src = 3 - int(root.name[-1])
    order = read(root / f'order-double-{src}-0.json')['order']
    # Server starts once for setup, then once per treatment.
    runs = []
    for s in sender.read_text().splitlines():
        if s.startswith('gridftp_control_server listening'):
            runs.append([])
        elif 'CPNETFLUX_TAIL' in s:
            match = re.fullmatch(r'CPNETFLUX_TAIL lane=(\d+) head=(\d+) selected=(\d+)', s)
            assert match
            runs[-1].append(tuple(map(int, match.groups())))
    assert len(runs) == 1 + len(order) and not runs[0]
    for alg, events in zip(order, runs[1:]):
        raw = read(root / f'double-{src}-0-{alg}.json')
        data = raw['result']['report']['file_timings']
        plan = {x['range_id']: x for x in data}
        assert sorted(plan) == list(range(1, 33))
        assert 'smart' in alg or not events
        assert len({r[2] for r in events}) == len(events)
        for lane, head, selected in events:
            assert 9 <= head <= 16 and 17 <= selected < 32
            assert plan[selected]['channel_index'] == lane
        # With profiling off the shared bucket origin is not exported.
        # It lies within the process and no later than end minus the last tick.
        epoch = raw['result']['start'] * 1e9
        rejects = [t['mapped_write']['page_preparation']['first_reject_ns'] for t in data]
        first = min(((x-epoch)*1e-6 for x in rejects if x), default=None)
        buckets = collections.defaultdict(int)
        for t in data:
            for y in t['tmpfs_time']:
                buckets[y['tick']] += sum(y[k] for k in ('node0', 'node1', 'other'))
        uncertainty = raw['result']['seconds']*1000 - max(buckets)*50
        assert uncertainty >= 0
        lo = min(max(y['tick'] for t in data if t['channel_index']==i
                     for y in t['tmpfs_time']) for i in range(8))
        # Omit the first and last partial buckets, one around first rejection on each side,
        # and any bucket after the first lane's last frame.
        early = [buckets[k] for k in range(1,lo) if first is not None and (k+1)*50 <= first-50-uncertainty]
        late = [buckets[k] for k in range(1,lo) if first is not None and k*50 >= first+50]
        def gbps(seq):
            return st.mean(seq)*8/5e7 if seq else ''
        saves = [t['range_observation']['manifest_save'] for t in data]
        def total(k):
            return sum(x[k] for x in saves)
        mib = total('serialized_bytes') / (1 << 20)
        assert total('attempts') == total('publish_successes') == total('serialize_calls')
        yield dict(dst=3-src, mode=alg, switches=len(events),
                   lane_head_selected=' '.join('/'.join(map(str, r)) for r in events),
                   first_reject_client_ms=first, origin_bound_ms=uncertainty, early_ms=50*len(early), early_gbps=gbps(early),
                   late_ms=50*len(late), late_gbps=gbps(late),
                   attempts=total('attempts'), mib=mib,
                   serialize_ms_mib=total('serialize_seconds') * 1000 / mib,
                   **{k + '_ms': total(k + '_seconds') * 1000 for k in
                      ('save', 'serialize', 'record_prepare', 'range_validation', 'record_format',
                       'body_crc', 'temp_write', 'publish')},
                   wait_ms=sum(x['range_observation']['entry_lock_wait_seconds'] for x in data)*1000)


def paired(records):
    for d, base in [('1', 'taper'), ('2', 'stripetaper')]:
        subset = [x for x in records if x['dst'] == d]
        for rep in sorted({x['rep'] for x in subset}):
            by = {x['mode']: x for x in subset if x['rep'] == rep}
            keys = [pre+base for pre in ['', 'packed', 'smart', 'packedsmart']]
            assert sorted(by) == sorted(keys)
            for key in ('gbps', 'cpu_gib', 'rwnd_pct', 're_pct', 'oob', 'napi_count', 'seconds'):
                a, b, c, z = [float(by[k][key]) for k in keys]
                yield dict(dst=d, rep=rep, measure=key, packed_vs_base=b-a, service_vs_base=c-a,
                           combined_vs_base=z-a, packed_main=((b-a)+(z-c))/2,
                           service_main=((c-a)+(z-b))/2, interaction=z-c-b+a)


def strata(records):
    groups = collections.defaultdict(list)
    for x in records:
        free = ast.literal_eval(x['start_free'])
        # Normal-zone counts of 2 MiB units from orders >= 9, not guaranteed allocations.
        for key, value in [('napi', x['napi_count']),
                           ('free_2m_target', int(min(free.values()) >= 8192//len(free))),
                           ('mode', x['mode'])]:
            groups[x['dst'], key, value].append(x)
    for (dst, key, value), rows in sorted(groups.items()):
        def med(k):
            return st.median(float(x[k]) for x in rows)
        def total(k):
            return sum(int(x[k]) for x in rows)
        yield dict(dst=dst, group=key, value=value, n=len(rows),
                   gbps=med('gbps'), cpu_gib=med('cpu_gib'), faults=med('faults'),
                   oob=med('oob'), re_pct=med('re_pct'), shared_flows=total('shared'),
                   all_flows=8*len(rows), shared_rebytes=total('shared_rebytes'),
                   all_rebytes=total('rebytes'), ids=' '.join(x['napi_count'] for x in rows),
                   samples=' '.join(x['file'] for x in rows))


def lanes(root, record):
    raw = read(root / record['file'])
    sender = {(x['local_port'], x['peer_port']): x for x in raw['after'][record['src']][1]}
    report = raw['result']['report']
    assert report['compression_policy'] == 'off'
    assert report['receiver_policy']['final_verify_policy_effective'] == 'verified_chunks'
    endpoints = [x for x in report['lane_endpoints'] if x['data_connections']]
    counts = collections.Counter(x['tcp_last_incoming_napi_id'] for x in endpoints)
    total = 0
    times = report.get('file_timings', [])
    for e in sorted(endpoints, key=lambda x: x['channel_index']):
        assert e['source_port_bind_attempts'] == 0 and e['planned_rx_queue'] is None
        assert e['receive_candidates'] == 0
        i = e['channel_index']
        napi = e['tcp_last_incoming_napi_id']
        tx = sender[e['data_peer_port'], e['data_local_port']]
        unit = 128 << 20
        n = tx['bytes_acked'] // unit * unit
        assert 0 < n and 0 <= tx['bytes_acked'] - n < 16 << 20
        total += n
        row = dict(campaign=record['campaign'], dst=record['dst'], rep=record['rep'], mode=record['mode'],
                   channel=i, start_node=e['receive_start_node'],
                   last_cpu=e['tcp_last_incoming_cpu'], napi=napi, sharing=counts[napi], assigned_mib=n >> 20,
                   acked=tx['bytes_acked'], retrans=tx['retrans_total'], rebytes=tx['bytes_retrans'],
                   busy_ms=tx['busy_time_us']/1000, rwnd_pct=100*tx['rwnd_limited_us']/tx['busy_time_us'])
        if times:
            spans = sorted([x for x in times if x['channel_index']==i], key=lambda x:x['range_id'])
            assert sum(x['length'] for x in spans) == n
            assert spans[0]['range_id'] <= 8
            row.update(ranges=' '.join(str(x['range_id']) for x in spans),
                       last_tick=max(y['tick'] for x in spans for y in x['tmpfs_time']))
            for name, part in [('first', spans[:1]), ('rest', spans[1:])]:
                amount = sum(x['length'] for x in part)
                seconds = sum(x['wall_seconds'] for x in part)
                row.update({name+'_gbps': amount*8e-9/seconds if seconds else '',
                            name+'_prep_cpu': sum(x['mapped_write']['page_preparation']['cpu_seconds'] for x in part),
                            name+'_io_s': sum(x['payload_io_seconds'] for x in part),
                            name+'_wait_s': sum(x['range_observation']['entry_lock_wait_seconds'] for x in part)})
        yield row
    assert total == 16 << 30


if __name__ == '__main__':
    assert __debug__
    archive, out = map(Path, sys.argv[1:])
    records = list(csv.DictReader((out/'trials.csv').open()))
    observations = [z for x in records for z in lanes(archive/('rx-'+x['campaign']), x)]
    keys = tuple(dict.fromkeys(k for row in observations for k in row))
    observations = [{k:row.get(k,'') for k in keys} for row in observations]
    save(out/'lanes.csv', observations)
    for x in records:
        flows = [z for z in observations if all(z[k] == x[k] for k in ('campaign','mode','rep'))]
        assert len(flows)==8 and sum(z['rebytes'] for z in flows)==int(x['rebytes'])
        valid = all(z['start_node'] >= 0 for z in flows)
        x['start0'] = sum(z['start_node']==0 for z in flows) if valid else ''
        assert valid == (not x['campaign'].startswith('bare-'))
        x['busy_spread'] = max(z['busy_ms'] for z in flows)-min(z['busy_ms'] for z in flows)
        x['max_lane_mib'] = max(z['assigned_mib'] for z in flows)
    save(out/'placement.csv', [{k:x[k] for k in (
        'campaign','dst','rep','mode','position','start_free','start0','napi_count','gbps',
        'cpu_gib','rwnd_pct','oob','re_pct','busy_spread','max_lane_mib')} for x in records])
    timed = []
    for dst in (2, 1):
        root = archive / f'rx-dispatch-check{dst}'
        if any(x['campaign'] == root.name[3:] for x in records):
            sender = out/f'sender{3-dst}.txt'
            timed.extend(timing(root, sender))
    if timed:
        save(out/'cost.csv', timed)
    bare = [x for x in records if x['campaign'].startswith('bare-dispatch')]
    if bare:
        save(out/'effects.csv', list(paired(bare)))
        save(out/'strata.csv', list(strata(bare)))
    confirm = [x for x in records if x['campaign'].startswith('bare-recheck-')]
    if confirm:
        for camp in sorted({x['campaign'] for x in confirm}):
            group = [x for x in confirm if x['campaign']==camp]
            assert len(group)==8
            for mode in {x['mode'] for x in group}:
                positions = [x['position'] for x in group if x['mode']==mode]
                assert sorted(positions)==['1','1','2','2']
            for rep in '0123':
                assert sorted(x['position'] for x in group if x['rep']==rep)==['1','2']
        save(out/'confirm-strata.csv', list(strata(confirm)))
