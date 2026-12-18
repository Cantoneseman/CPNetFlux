"""Recompute only decimal 25 GB CPNetFlux V3 samples from R1 archives."""
import collections
import hashlib
from pathlib import Path
import statistics as st
import sys

sys.path.insert(0,'docs/experiments/receive-sustain')
from audit import read, save
from timeline import join

SIZE = 25_000_000_000
G = 1 << 30
M = 1 << 20
MODES = {'auto':'', 'packedstripetaper':'', 'packedsmarttaper':'',
         'packedoverlapstripetaper':'overlap', 'packedoverlap4stripetaper':'overlap4',
         'packedoverlap6stripetaper':'overlap6', 'packedsmartframe4taper':'frame4',
         'packedsmartoverlaptaper':'overlap', 'peekpackedsmarttaper':'',
         'peekpackedoverlap6stripetaper':'overlap6'}


def analyze(root, path, links, flows, ticks, phases):
    x=read(path)
    mode=x['alg']
    src=str(x['src'])
    dst=str(3-int(src))
    name=root.name[3:]
    prof=name.startswith('diag-')
    assert prof or name.startswith('bare-')
    assert x['label']==path.stem
    path_mode=mode
    trial=''
    for prefix in ('device','sync','ahead','demand','probe'):
        if mode.startswith(prefix):
            trial=prefix
            path_mode=mode.removeprefix(prefix)
            assert path_mode in ('packedsmarttaper','packedoverlap6stripetaper')
            break
    assert x['k']=='gb25' and x['bytes']==SIZE and path_mode in MODES
    result=x['result']
    u=result['client']
    report=result['report']
    times=report.get('file_timings',[])
    before=x['before']
    after=x['after']
    def delta(k,h=dst):
        return after[h][0][k]-before[h][k]
    def local(h):
        return '192.168.100.'+h
    def tot(key):
        return sum(t['mapped_write']['page_preparation'][key] for t in times)
    source=read(root/f'gb25-source-{src}.json')
    assert len(source['hashes'])==1 and source['hashes']==x['target']['hashes']
    assert result['rc']==0 and report['result']=='pass' and report['completed_files']==1
    assert report['bytes_transferred']==SIZE and report['connections']==report['file_parallelism']==8
    assert report['actual_transport']=='v3' and report['data_transport']=='tcp'
    assert report['checksum_algorithm']=='crc32c' and report['compression_policy']=='off'
    assert report['receiver_policy']['manifest_flush_interval_chunks']==16
    assert report['receiver_policy']['range_checkpoint_batch_chunks_effective']==256
    assert report['receiver_policy']['final_verify_policy_effective']=='verified_chunks'
    assert report['automatic_tcp_download'] and not report['resume'] and not report['buffered_tmpfs_bytes']
    assert report['data_frame_logical_bytes']==262144
    assert not report['control_tls_verified'] and not report['data_tls_verified']
    assert report['handoff_readv_bytes']==(SIZE if dst=='2' and mode!='auto' else 0)
    assert report['receive_handoff_interval_bytes']==(4*M if report['handoff_readv_bytes'] else 0)
    env=result['mode_env']
    assert env.get('CPNETFLUX_EXPERIMENTAL_RX_TRIAL','')==MODES[path_mode]
    assert env.get('CPNETFLUX_EXPERIMENTAL_RX_DEVICE')==('1' if trial=='device' else None)
    assert env.get('CPNETFLUX_EXPERIMENTAL_RX_TAIL')==(trial if trial in ('sync','ahead','demand','probe') else None)
    assert env.get('CPNETFLUX_EXPERIMENTAL_RX_LOOKAHEAD')==('1' if mode.startswith('peek') else None)
    assert env.get('CPNETFLUX_EXPERIMENTAL_PACKED_CHECKPOINT')==('1' if path_mode.removeprefix('peek').startswith('packed') else None)
    assert env.get('CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO')==(
        None if mode=='auto' else 'stripe2m' if 'stripe' in mode else 'inline2m')
    assert env.get('CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME')==(None if mode=='auto' else 'populate')
    assert x['layout']==('' if mode=='auto' else 'taper')
    assert x['service']==('smart' in mode) and not x['forecast']
    assert ('--phase-timing' in result['argv'])==prof and bool(times)==prof
    assert all((env.get(k)=='1')==prof for k in (
        'CPNETFLUX_TMPFS_WINDOWS','CPNETFLUX_RECEIVER_CPU_PROFILE','CPNETFLUX_RECEIVER_PAGE_FAULT_PROFILE'))
    assert not result['profile'] and not result.get('imc')
    assert abs(x['gbps']-SIZE*8e-9/result['seconds'])<1e-6
    assert abs(x['verified_seconds']-result['seconds']-x['target']['seconds'])<1e-6
    assert delta('tx_bytes',src)>=SIZE and delta('rx_bytes')>=SIZE
    common=dict(tag=name,src=src,dst=dst,rep=x['i'],mode=mode)
    orders=read(root/f"order-gb25-{src}-{x['i']}.json")
    snap=read(root/'start.json')
    for h in ('1','2'):
        assert bool(after[h][2])==prof and len(after[h][1])==16
        route=snap[h][f'ip route get {local(str(3-int(h)))} from {local(h)}'].splitlines()[0]
        assert 'dev eno17095np0' in route
        counters={k:delta(k,h) for k in ('tx_bytes','rx_bytes','rx_out_of_buffer','rx_discards_phy',
            'rx_crc_errors_phy','tx_errors_phy','tx_discards_phy','pswpin','swapout','oom_kill','softnet')}
        assert min(counters.values())>=0 and not counters['oom_kill']
        links.append(dict(**common,host=h,route=route.split(' uid')[0],**counters,
                          free_before=before[h]['free'],free_after=after[h][0]['free'],
                          mem_after=after[h][0]['avail'],snapshot=hashlib.sha256((root/'start.json').read_bytes()).hexdigest()))
    endpoints=[e for e in report['lane_endpoints'] if e['data_connections']]
    assert sorted(e['channel_index'] for e in endpoints)==list(range(8))
    ids=collections.Counter(e['tcp_last_incoming_napi_id'] for e in endpoints)
    tx={(r['local_port'],r['peer_port']):r for r in after[src][1]}
    sessions=[]
    for e in sorted(endpoints,key=lambda e:e['channel_index']):
        for k in ('data','control'):
            assert e[k+'_local_address']==local(dst) and e[k+'_peer_address']==local(src)
        assert not e['source_port_bind_attempts'] and e['planned_rx_queue'] is None
        port=e['data_peer_port']
        assert 59000<=port<59016
        t=tx[port,e['data_local_port']]
        assert t['busy_time_us']
        napi=e['tcp_last_incoming_napi_id']
        sessions.append(t)
        flows.append(dict(**common,lane=e['channel_index'],napi=napi,sharing=ids[napi],
            acked=t['bytes_acked'],retrans=t['retrans_total'],rebytes=t['bytes_retrans'],
            rwnd_pct=100*t['rwnd_limited_us']/t['busy_time_us']))
    def net(k):
        return sum(t[k] for t in sessions)
    assert len(set(t['local_port'] for t in sessions))==8 and SIZE<=net('bytes_acked')<SIZE+64*M
    row=dict(**common,position=orders['order'].index(mode)+1,seed=orders['seed'],gbps=x['gbps'],
             seconds=result['seconds'],sha_s=x['target']['seconds'],with_sha_s=x['verified_seconds'],
             with_sha_gbps=SIZE*8e-9/x['verified_seconds'],source_sha_s=source['seconds'],
             cpu_gib=(u['ru_utime']+u['ru_stime'])*G/SIZE,host_cpu_gib=delta('cpu')*G/SIZE,
             faults=u['ru_minflt'],major=u['ru_majflt'],rwnd_pct=100*net('rwnd_limited_us')/net('busy_time_us'),
             retrans=net('retrans_total'),rebytes=net('bytes_retrans'),re_pct=net('bytes_retrans')*100/SIZE,
             oob=delta('rx_out_of_buffer'),phy=delta('rx_discards_phy'),softirq=delta('softirq'),
             ids=len(ids),shape='+'.join(map(str,sorted(ids.values(),reverse=True))),
             shared_bytes=sum(f['rebytes'] for f in flows[-8:] if f['sharing']>1),
             host_collapses=delta('thp_collapse_alloc'),free_2m=sum(before[dst]['free_2m_units'].values()),
             swap=sum(delta(k,h) for h in ('1','2') for k in ('pswpin','swapout')),
             payload=source['hashes'][0],file=path.name,sha256=hashlib.sha256(path.read_bytes()).hexdigest())
    if not prof:
        return row
    if 'overlap' in mode:
        assert tot('ahead_batches')>0
        limit=4 if 'overlap4' in mode else 6 if 'overlap6' in mode else 8
        assert max(t['mapped_write']['page_preparation']['peak'] for t in times)<=limit
    assert len(times)==(16 if mode=='auto' else 32)
    plan=sorted(times,key=lambda t:t['range_id'])
    offset=0
    for i,t in enumerate(plan):
        assert t['range_id']==i+1 and t['offset']==offset and t['length']>0
        assert not t['tmpfs_time_overflow'] and t['tmpfs_tick_ms']==50
        assert t['mapped_write']['map_calls']==t['mapped_write']['unmap_calls']
        assert not t['mapped_write']['map_failures']
        assert t['mapped_write']['direct_received_bytes']==t['length']
        offset+=t['length']
        if mode!='auto':
            units=sum(([10]*8+[4]*8+[1]*16)[:i+1])
            assert offset==(SIZE if i==31 else 2*M*(SIZE*units//(256*M)))
    assert offset==SIZE
    if mode!='auto':
        demand=sum(t['mapped_write']['page_preparation'].get('demand_bytes',0) for t in times)
        if trial=='demand':
            assert demand>0 and tot('frame_attempts')==tot('frame_bytes')==0
        else:
            assert demand==0
        assert tot('frame_bytes')+tot('collapsed_bytes')+demand==SIZE
        assert tot('frame_bytes')+demand==tot('bypass_bytes') and tot('frame_failures')==0
        assert tot('collapse_attempts')==tot('collapsed_bytes')//(2*M)+tot('failures')
    saves=sum(t['range_observation']['manifest_save']['attempts'] for t in times)
    assert saves==sum(t['range_observation']['checkpoint_manifest_flush_calls'] for t in times)+3
    trace=join(root,row)
    end=[max(e['tick_ms'] for e in trace if e[f'lane{i}']) for i in range(8)]
    first=min(end)
    running=longest=0
    for e in trace:
        running=running+50 if e['gbps']>=90 else 0
        longest=max(longest,running)
        if e['tick_ms']>=first:
            e['phase']='finish'
    ticks.extend(dict(tag=name,rep=x['i'],**e) for e in trace)
    def rate(vals):
        return st.mean(v['gbps'] for v in vals) if vals else ''
    for phase in dict.fromkeys(e['phase'] for e in trace):
        z=[e for e in trace if e['phase']==phase]
        def agg(k):
            return sum(e[k] for e in z)
        phases.append(dict(**common,phase=phase,begin_ms=z[0]['tick_ms'],ms=50*len(z),gbps=rate(z),
                rq_mib=st.median(e['rq_mib'] for e in z),rwnd_pct=100*agg('limited_us')/max(1,agg('busy_us')),
                **{k:agg(k) for k in ('oob','phy','rebytes','retrans','softirq_jiffies','worker_minor',
                                       'span_lane_s','read_lane_s','crc_lane_s','collapse_mib')},
                queue_count=st.median(e['active_rx_queues'] for e in z)))
    row.update(saves=saves,coverage=100*tot('collapsed_bytes')/SIZE,early1=rate(trace[:20]),
               second1=rate(trace[20:40]),third1=rate(trace[40:60]) if len(trace)>=60 else '',
               bulk=rate([e for e in trace if e['tick_ms']<first]),tail_ms=max(end)-first,
               first_reject_ms=trace[0]['first_reject_ms'],rejects=tot('failures'),longest_ms=longest,
               peak250=max(rate(trace[i:i+5]) for i in range(len(trace)-4)),
               ahead=tot('ahead_batches'),prep_cpu=tot('cpu_seconds'),prep_wait=tot('wait_seconds'),
               frame_wait=tot('ordinary_wait'),peak=max(t['mapped_write']['page_preparation']['peak'] for t in times),
               read_cpu=sum(t['receiver_cpu_observation']['socket_read_cpu_seconds'] for t in times),
               crc_cpu=sum(t['receiver_cpu_observation']['crc_cpu_seconds'] for t in times))
    return row


def main(archive,out,tags,expected='abb3aacb136ee54186ae303c009c7c692dd706c3'):
    assert __debug__ and tags and len(tags)==len(set(tags))
    out.mkdir(exist_ok=True,parents=True)
    trials,links,flows,ticks,phases,groups,pairs=[],[],[],[],[],[],[]
    versions=set()
    for tag in tags:
        root=archive/('rx-'+tag)
        assert read(root/'start.json')==read(root/'end.json')
        for host in ('1','2'):
            assert read(root/f'clean{host}.json')=={'tmpfs':True}
        stamps=[p for p in root.glob('?????????.json') if (archive/(p.stem+'.id')).is_file()]
        assert len(stamps)==1
        stamp=read(stamps[0])
        assert stamp==(archive/(stamps[0].stem+'.id')).read_text()
        versions.add(stamp)
        spec=read(root/'groups.json')
        kind,count,arms=spec['groups'][0].split(':')
        assert kind=='gb25' and len(spec['groups'])==1
        arms=arms.split(',')
        n=int(count)
        local=[analyze(root,p,links,flows,ticks,phases) for p in sorted(root.glob('gb25-?-?-*.json'))]
        assert len(local)==n*len(arms)
        trials.extend(local)
        for i in range(n):
            part=[x for x in local if x['rep']==i]
            assert sorted(x['mode'] for x in part)==sorted(arms)
            assert all(x['src']==('1' if spec['direction']=='forward' else '2') for x in part)
        if tag.startswith('bare-'):
            assert n==4 and len(arms) in (2,4)
            if len(arms)==4:
                for m in arms:
                    assert sorted(x['position'] for x in local if x['mode']==m)==[1,2,3,4]
            for a in arms:
                for b in arms:
                    if a==b:continue
                    pa=[x['position'] for x in local if x['mode']==a]
                    pb=[x['position'] for x in local if x['mode']==b]
                    assert sum(i<j for i,j in zip(pa,pb))==n//2
        for m in arms:
            subset=[x for x in local if x['mode']==m]
            g=dict(tag=tag,dst=subset[0]['dst'],mode=m,n=n)
            for k in ('gbps','cpu_gib','seconds','sha_s','with_sha_s','with_sha_gbps','faults','rwnd_pct',
                      'host_cpu_gib','softirq','host_collapses','ids'):
                g[k]=st.median(r[k] for r in subset)
            rates=[r['gbps'] for r in subset]
            g.update(minimum=min(rates),maximum=max(rates),sd=st.stdev(rates) if n>1 else '',
                     **{k:sum(x[k] for x in subset) for k in ('oob','phy','rebytes','retrans','shared_bytes','swap')})
            g['re_pct']=100*g['rebytes']/(n*SIZE)
            groups.append(g)
            if tag.startswith('bare-'):
                for ctrl in arms[:arms.index(m)]:
                    for z in subset:
                        a=next(x for x in local if x['mode']==ctrl and x['rep']==z['rep'])
                        pairs.append(dict(tag=tag,dst=a['dst'],rep=a['rep'],control=ctrl,test=m,
                           order='AB' if a['position']<z['position'] else 'BA',base=a['gbps'],candidate=z['gbps'],
                           change=100*(z['gbps']/a['gbps']-1),same_shape=int(z['shape']==a['shape']),
                           **{k+'_diff':z[k]-a[k] for k in ('gbps','cpu_gib','oob','phy','rebytes','rwnd_pct','faults')}))
    assert len(versions)==1 and len(set(r['payload'] for r in trials))==1
    assert len(set(x['snapshot'] for x in links))==1
    assert len(flows)==8*len(trials) and len(links)==2*len(trials)
    stamp=versions.pop()
    assert len(expected)==40 and stamp.splitlines()[0]==expected
    save(out/'build.csv',[dict(revision=stamp.splitlines()[0],config=stamp.splitlines()[1].split()[0],
             stamp=hashlib.sha256(stamp.encode()).hexdigest(),**{k:v for v,k in (s.split() for s in stamp.splitlines()[-4:])})])
    for name,rows in [('trials',trials),('groups',groups),('network',links),('flows',flows),
                      ('ticks',ticks),('phases',phases),('pairs',pairs)]:
        if rows:
            keys=list(dict.fromkeys(k for row in rows for k in row))
            save(out/(name+'.csv'),[{k:r.get(k,'') for k in keys} for r in rows])
    print('Verified',len(trials),'files',len(flows),'flows',len(ticks),'ticks',trials[0]['payload'])
    print('Host deltas',[(k,sum(r[k] for r in links)) for k in
             ('rx_crc_errors_phy','tx_errors_phy','tx_discards_phy','pswpin','swapout','oom_kill','softnet')])
    print('Major faults',sum(r['major'] for r in trials),'minimum free',min(r['free_after'] for r in links))


if __name__=='__main__':
    main(Path(sys.argv[1]),Path(sys.argv[2]),sys.argv[3:])
