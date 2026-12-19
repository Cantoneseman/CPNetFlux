"""Offline verification of standard, compatible, explicit and fallback paths. Run with python3 -B."""
import collections
import hashlib
import json
from pathlib import Path
import statistics as st
import sys

sys.path.insert(0, 'docs/experiments/tcp-freeze')
from accept import settings, program, identity, read, export, SIZE, M
from audit_tcp import join, trials_all
import phase

G = 1 << 30
med = st.median
def verify(root, path, version, table):
    data = read(path)
    tag = root.name[3:]
    src, dst = str(data['src']), str(3-data['src'])
    mode = data['alg']
    rep = data['i']
    who = dict(tag=tag, dst=dst, src=src, rep=rep, mode=mode)
    c = data['result']
    r = c['report']
    plan = r['tcp_download_plan']
    source = read(root/f'gb25-source-{src}.json')
    assert source['hashes'] == data['target']['hashes'] and len(source['hashes']) == 1
    assert c['rc']==0 and data['bytes']==r['bytes_transferred']==SIZE
    assert r['result']=='pass' and r['completed_files']==1 and not r['failed_files']
    assert r['actual_transport']=='v3' and r['data_transport']=='tcp' and r['automatic_tcp_download']
    assert r['actual_file_scheduling']=='dynamic' and r['data_frame_logical_bytes']==262144
    assert r['connections']==r['file_parallelism']==r['data_connect_count']==8
    assert r['checksum_algorithm']=='crc32c' and r['compression_policy']=='off'
    assert not r['control_tls_verified'] and not r['data_tls_verified'] and not r['resume']
    assert not r['fallback_reason'] and not r['handoff_copy_bytes'] and not r['buffered_tmpfs_bytes']
    pol = r['receiver_policy']
    assert pol['manifest_flush_interval_chunks']==16 and pol['range_checkpoint_batch_chunks_effective']==256
    assert pol['commit_sync_policy']=='none' and pol['preallocate_mode']=='off'
    assert pol['final_verify_policy_effective']=='verified_chunks'
    diag = tag.startswith('diag-')
    expected = program(root.parent,version,tag,path.stem,src,dst)
    if mode=='compat':
        expected += ['--tcp-download-policy','compatible']
        assert plan['reason']=='user-compatible'
    if mode=='performance':
        expected += ['--tcp-download-policy','performance']
    if 'policy' in plan:
        assert plan['policy']==dict(compat='compatible',performance='performance').get(mode,'auto')
    sender, client = settings('auto' if mode in ('compat','performance') else mode)
    if diag:
        expected += ['--phase-timing','on']
        client.update(CPNETFLUX_TMPFS_WINDOWS='1',CPNETFLUX_RECEIVER_CPU_PROFILE='1',
                      CPNETFLUX_RECEIVER_PAGE_FAULT_PROFILE='1')
    assert c['argv']==expected and (sender,client)==(data['sender_env'],c['mode_env'])
    assert bool(r.get('file_timings'))==diag and not c['profile']
    assert r['persistent_lane_range_completed']==[plan['ranges']]
    explicit = mode not in ('compat','auto','performance')
    fast = plan['selected'] in ('service-inline','taper-overlap6')
    windows=plan.pop('preparation_windows',[])
    if windows:
        assert fast and diag
        assert len(windows)==min(128,plan['pressure_samples'])
        assert windows[0]['permits']==({'1':4,'2':3} if mode=='auto' else {'1':8,'2':6})[dst]
        for i,w in enumerate(windows):
            assert w['ms']>=0 and (not i or w['ms']>=windows[i-1]['ms'])
            assert 3<=w['permits']<=(8 if dst=='1' else 6)
            assert w['frames'] in ((0,) if dst=='1' else (2,4,6,8))
            assert w['lane_queued']>=-1 and w['jobs']>=0
            table['admission'].append(dict(**who,index=i,**w))
        if plan['pressure_samples']<=128:
            assert sum(w['oob'] for w in windows)==plan['observed_oob']
            assert sum(w['phy'] for w in windows)==plan['observed_phy']
    if 'bounded_send_lanes' in plan:
        assert 0<=plan['bounded_send_lanes']<=8
        if not fast:assert not plan['bounded_send_lanes']
    if 'max_send_budget' in plan:
        requested=524288 if dst=='1' else 393216
        assert plan['max_send_budget']==(requested if plan['bounded_send_lanes'] else 0)
    if 'max_notsent_lowat' in plan:
        assert plan['max_notsent_lowat']==(32768 if fast else 0)
    if 'split_data_frames' in plan:
        # 32 leases start on 2 MiB boundaries. The last 113,152 B is also split.
        assert plan['split_data_frames']==((SIZE+262143)//262144 if fast else 0)
    if 'frame_backpressure_lanes' in plan:
        # Both test machines provide the default unsent-queue policy.
        assert plan['frame_backpressure_lanes']==(8 if fast else 0)
    if 'direct_bytes' in plan:assert plan['direct_bytes']==SIZE
    if 'direct_bytes' in plan and not fast:
        assert plan['selected']==('explicit' if explicit else 'compatible')
        assert plan['packed_ranges']==(32 if explicit else 0)
        if mode=='auto':assert plan['reason']=='automatic-direct'
    if fast:
        assert mode in ('auto','performance') and plan['selected']==('service-inline' if dst=='1' else 'taper-overlap6')
        assert plan['ranges']==plan['packed_ranges']==32
        if dst=='1':assert not plan['ahead_batches']
        else:assert plan['ahead_batches']>0 or plan.get('ahead_suppressed') or plan['fallback']
        if 'pressure_samples' in plan:
            assert 0 < plan['min_permits'] <= plan['last_permits'] <= (8 if dst=='1' else 6)
            assert plan['decreases']+plan['recoveries']<=plan['pressure_samples']
            assert plan['observed_phy']==0 or plan['fallback']=='rx-physical-drop'
    else:
        assert plan['ranges']==(32 if explicit else 16)
        if not explicit:assert plan['attempts']==plan['packed_ranges']==0
    if explicit:
        pages=sorted(c['counts'])
        assert len(pages)==32
        offset=0
        for i,p in enumerate(pages,1):
            units=sum(([10]*8+[4]*8+[1]*16)[:i])
            end=SIZE if i==32 else 2*M*(SIZE*units//(256*M))
            assert p[0]==i and p[1]==end-offset
            offset=end
        for i,k in enumerate(('attempts','collapsed_bytes','failures','frame_bytes','frame_failures')):
            assert sum(p[(2,3,4,6,7)[i]] for p in pages)==plan[k]
    if explicit or fast:
        assert plan['attempts']==plan['collapsed_bytes']//(2*M)+plan['failures']
        if 'noncollapsed_bytes' in plan:
            assert plan['collapsed_bytes']+plan['noncollapsed_bytes']==SIZE
            assert plan['frame_bytes']<=plan['noncollapsed_bytes']
            if plan['frame_bytes']<plan['noncollapsed_bytes']:assert plan['fallback']
        else:assert plan['collapsed_bytes']+plan['frame_bytes']==SIZE and not plan['frame_failures']
    if 'space-' in tag:
        assert plan['reason']=='memory-headroom' and not fast and not explicit
    assert r['handoff_readv_bytes']==(SIZE if (fast or explicit) and dst=='2' else 0)
    assert r['receive_handoff_interval_bytes']==(4*M if r['handoff_readv_bytes'] else 0)
    order=read(root/f'order-gb25-{src}-{rep}.json')
    before,after=data['before'],data['after']
    def delta(key,h=dst):
        return after[h][0][key]-before[h][key]
    snap=read(root/'start.json')
    for h in '12':
        route=snap[h][f'ip route get 192.168.100.{3-int(h)} from 192.168.100.{h}'].splitlines()[0]
        assert 'dev eno17095np0' in route and len(after[h][1])==16 and bool(after[h][2])==diag
        counts={k:delta(k,h) for k in ('tx_bytes','rx_bytes','rx_out_of_buffer','rx_discards_phy',
                 'rx_crc_errors_phy','tx_errors_phy','tx_discards_phy','pswpin','swapout','oom_kill','softnet')}
        assert min(counts.values())>=0 and not counts['oom_kill']
        assert not any(counts[k] for k in ('rx_crc_errors_phy','tx_errors_phy','tx_discards_phy'))
        for k in ('rx_prio0_discards','tx_pause_ctrl_phy','rx_pause_ctrl_phy','tx_global_pause_duration'):
            if k in before[h]:
                counts[k]=delta(k,h)
                assert counts[k]>=0
        entry=dict(**who,host=h,route=route.split(' uid')[0],**counts)
        for name,obs in [('start',before[h]),('end',after[h][0])]:
            entry[name+'_available']=obs['avail']
            entry[name+'_space']=obs['free']
            for key,n in obs['free_2m_units'].items():entry[f'{name}_node{key}_2m']=n
            for node,mem in obs['nodes'].items():
                for k,v in mem.items():entry[f'{name}_{node}_{k}_kib']=v
        table['links'].append(entry)
    assert delta('tx_bytes',src)>=SIZE and delta('rx_bytes')>=SIZE
    endpoints=[e for e in r['lane_endpoints'] if e['data_connections']]
    assert sorted(e['channel_index'] for e in endpoints)==list(range(8))
    tx={(e['local_port'],e['peer_port']):e for e in after[src][1]}
    sessions=[]
    for e in endpoints:
        for kind in ('data','control'):
            assert e[kind+'_local_address']=='192.168.100.'+dst and e[kind+'_peer_address']=='192.168.100.'+src
        port=e['data_peer_port']
        assert 59000<=port<59016 and not e['source_port_bind_attempts'] and e['planned_rx_queue'] is None
        t=tx[port,e['data_local_port']]
        assert t['busy_time_us'] and t not in sessions
        sessions.append(t)
        table['flows'].append(dict(**who,lane=e['channel_index'],acked=t['bytes_acked'],retrans=t['retrans_total'],
              rebytes=t['bytes_retrans'],busy_us=t['busy_time_us'],limited_us=t['rwnd_limited_us'],
              sndbuf_limited_us=t['sndbuf_limited_us'],last_napi=e['tcp_last_incoming_napi_id'],
              last_rx_cpu=e['tcp_last_incoming_cpu']))
    def net(k):return sum(e[k] for e in sessions)
    assert SIZE<=net('bytes_acked')<SIZE+64*M
    u=c['client']
    assert abs(data['gbps']-200/c['seconds'])<1e-6
    assert abs(data['verified_seconds']-c['seconds']-data['target']['seconds'])<1e-6
    row=dict(**who,position=order['order'].index(mode)+1,seed=order['seed'],file=path.name,
             gbps=data['gbps'],seconds=c['seconds'],sha_s=data['target']['seconds'],with_sha_s=data['verified_seconds'],
             with_sha_gbps=200/data['verified_seconds'],source_sha_s=source['seconds'],
             cpu_gib=(u['ru_utime']+u['ru_stime'])*G/SIZE,host_cpu_gib=delta('cpu')*G/SIZE,
             sender_host_cpu_gib=delta('cpu',src)*G/SIZE,
             faults=u['ru_minflt'],major=u['ru_majflt'],rwnd_pct=100*net('rwnd_limited_us')/net('busy_time_us'),
             sndbuf_pct=100*net('sndbuf_limited_us')/net('busy_time_us'),
             retrans=net('retrans_total'),rebytes=net('bytes_retrans'),re_pct=net('bytes_retrans')*100/SIZE,
             oob=delta('rx_out_of_buffer'),phy=delta('rx_discards_phy'),softirq=delta('softirq'),
             free_2m=sum(before[dst]['free_2m_units'].values()),compact_stall=delta('compact_stall'),
             compact_fail=delta('compact_fail'),compact_success=delta('compact_success'),
             swap=sum(delta(k,h) for h in '12' for k in ('pswpin','swapout')),
             coverage=100*plan['collapsed_bytes']/SIZE,ordinary=SIZE-plan['collapsed_bytes'],
             handoff=r['handoff_readv_bytes'],**plan,payload=source['hashes'][0],
             sha256=hashlib.sha256(path.read_bytes()).hexdigest())
    table['runtime'].append(dict(**who,argv=' '.join(expected),client=json.dumps(client,sort_keys=True),
               server=json.dumps(sender,sort_keys=True),plan=plan['selected'],reason=plan['reason'],
               frame=r['data_frame_logical_bytes'],checksum=r['checksum_algorithm'],**pol))
    if diag:
        times=sorted(r['file_timings'],key=lambda t:t['range_id'])
        assert len(times)==plan['ranges']
        assert sum(t['mapped_write']['direct_received_bytes'] for t in times)==SIZE
        start=0
        for i,t in enumerate(times,1):
            assert t['offset']==start and t['range_id']==i and not t['tmpfs_time_overflow']
            start+=t['length']
            if fast:
                units=sum(([10]*8+[4]*8+[1]*16)[:i])
                assert start==(SIZE if i==32 else 2*M*(SIZE*units//(256*M)))
        assert start==SIZE
        trace=join(root,row)
        last=[max(e['tick_ms'] for e in trace if e[f'lane{i}']) for i in range(8)]
        row['tail_ms']=max(last)-min(last)
        longest=running=0
        for e in trace:
            e['active']=sum(e[f'lane{i}']>0 for i in range(8))
            e['interval']=e['tick_ms']//1000
            running=running+50 if e['gbps']>=90 else 0
            longest=max(longest,running)
            table['ticks'].append(dict(tag=tag,rep=rep,**e))
        row['longest_ms']=longest
        row['prep_cpu_gib']=sum(t['mapped_write']['page_preparation']['cpu_seconds'] for t in times)*G/SIZE
        for k in ('header','direct','crc','state','lease'):
            row[k+'_cpu_gib']=sum(t['receiver_cpu_observation'][k+'_cpu_seconds'] for t in times)*G/SIZE
    return row

def evaluate(tag, rows, table):
    modes = {v['mode'] for v in rows}
    results = {}
    for mode in sorted(modes):
        group = sorted((x for x in rows if x['mode']==mode),key=lambda x:x['rep'])
        n=len(group)
        assert [v['rep'] for v in group]==list(range(n))
        vals=[r['gbps'] for r in group]
        sd=st.stdev(vals) if n>1 else 0
        report=dict(tag=tag,dst=group[0]['dst'],mode=mode,n=n,low=min(vals),high=max(vals),
                    sd=sd,cv=100*sd/st.mean(vals),oob_mean=st.mean(x['oob'] for x in group))
        for k in ('gbps seconds sha_s with_sha_s with_sha_gbps cpu_gib host_cpu_gib sender_host_cpu_gib faults major rwnd_pct sndbuf_pct '
                  'free_2m compact_stall coverage ordinary attempts failures retrans re_pct oob phy '
                  'tail_ms longest_ms prep_cpu_gib direct_cpu_gib crc_cpu_gib').split():
            if k in group[0]:report[k]=med(x[k] for x in group)
        for k in 'phy oob rebytes retrans major swap failures'.split():
            report[k+'_sum']=sum(x[k] for x in group)
        report['retrans_pct']=100*report['rebytes_sum']/(SIZE*n)
        table['summary'].append(report)
        results[mode]=report
    if len(modes)!=3:return
    exp,=modes-{'compat','auto'}
    for target,ref in [('auto','compat'),('auto',exp),(exp,'compat')]:
        a,b=results[target],results[ref]
        diffs=[]
        for i in range(a['n']):
            x,y=[next(k for k in rows if k['rep']==i and k['mode']==name) for name in (target,ref)]
            diff=dict(tag=tag,dst=a['dst'],rep=i,test=target,ref=ref,first=x['position']<y['position'],
                      gain_pct=100*(x['gbps']/y['gbps']-1))
            for k in ('gbps seconds with_sha_gbps cpu_gib host_cpu_gib sender_host_cpu_gib faults free_2m rwnd_pct rebytes '
                      'oob phy coverage compact_stall').split():
                diff[k]=x[k]-y[k]
            table['differences'].append(diff)
            diffs.append(diff)
        if len(diffs)%2==0:assert sum(d['first'] for d in diffs)*2==len(diffs)
        effect=dict(tag=tag,dst=a['dst'],test=target,ref=ref,wins=sum(d['gbps']>0 for d in diffs),
                    pair_median=med(d['gbps'] for d in diffs),low=min(d['gbps'] for d in diffs),
                    high=max(d['gbps'] for d in diffs),sd=st.stdev(d['gbps'] for d in diffs),
                    ratio=100*a['gbps']/b['gbps'],cpu_ratio=100*a['cpu_gib']/b['cpu_gib'],
                    rwnd_pp=a['rwnd_pct']-b['rwnd_pct'],extra_rebytes=a['rebytes_sum']-b['rebytes_sum'],
                    extra_oob=a['oob_sum']-b['oob_sum'],extra_phy=a['phy_sum']-b['phy_sum'])
        table['effects'].append(effect)
        if (target,ref)==('auto','compat'):
            candidate=results[exp]
            single=a['dst']=='1'
            metrics=dict(tag=tag,dst=a['dst'],old=b['gbps'],explicit=candidate['gbps'],new=a['gbps'],
                wins=effect['wins'],median_gain_pct=effect['ratio']-100,cv=a['cv'],
                cpu_vs_old_pct=effect['cpu_ratio'],cpu_vs_candidate_pct=100*a['cpu_gib']/candidate['cpu_gib'],
                candidate_pct=100*a['gbps']/candidate['gbps'],oob_mean=a['oob_mean'],
                re_pct=a['retrans_pct'],phy=a['phy_sum'])
            metrics.update(speed_ok=effect['wins']>=3 and effect['ratio']>=110 and a['cv']<=12,
                cpu_ok=a['cpu_gib']<b['cpu_gib'] and a['cpu_gib']<=1.1*candidate['cpu_gib'],
                net_ok=not a['phy_sum'] and a['retrans_pct']<=(.1 if single else .04)
                and a['oob_mean']<=(17000 if single else 7000),
                tracking_95=metrics['candidate_pct']>=95)
            if exp=='performance':
                product=[x for x in rows if x['mode']!='compat']
                metrics.update(n=a['n'],paired=a['n']>=4,stable_reference=not candidate['phy_sum'] and candidate['cv']<=12 and
                    all(x['selected']!='compatible' and not x['fallback'] and x['coverage']>=90
                        for x in product if x['mode']=='performance'),
                    active=all(x['selected']!='compatible' and not x['fallback']
                               for x in product if x['mode']=='auto'))
                metrics['reference_health']=not candidate['phy_sum'] and (
                    candidate['retrans_pct']<=(.1 if single else .04) and
                    candidate['oob_mean']<=(17000 if single else 7000))
                metrics['batch_ok']=all(metrics[k] for k in ('reference_health','speed_ok','cpu_ok','net_ok','tracking_95',
                                                              'paired','stable_reference','active'))
            table['gates'].append(metrics)
            print(tag,metrics)

def recovery(root, path, version, table):
    d=read(path)
    f,r=d['fresh'],d['resumed']
    src,dst=str(d['src']),str(d['dst'])
    argv=program(root.parent,version,root.name[3:],path.stem,src,dst)
    assert not d['sender_env'] and not d['restart_env'] and not f['fresh_env'] and not r['resume_env']
    assert f['fresh_argv']==argv and r['resume_argv']==argv+['--resume','--phase-timing','on']
    assert f['signal']=='SIGTERM' and not f['published_before_resume'] and f['partial_state']!='committed'
    assert r['resume_ranges']==16 and r['state']=='committed' and r['result']=='pass'
    assert 0<f['saved_bytes']==r['resume_skipped_bytes']<SIZE and f['checkpoint_chunks']>=12288
    assert len(f['live_data_ports'])==r['channels']==f['control_lanes']==8
    assert r['resume_skipped_bytes']+r['bytes_transferred']==SIZE
    assert r['checksum']=='crc32c' and r['policy']['manifest_flush_interval_chunks']==16
    assert r['policy']['range_checkpoint_batch_chunks_effective']==256
    assert read(root/f'gb25-source-{src}.json')['hashes']==d['target']['hashes']
    table['recovery'].append(dict(tag=root.name[3:],dst=dst,partial=f['checkpoint_chunks'],
         saved=f['saved_bytes'],skipped=r['resume_skipped_bytes'],sent=r['bytes_transferred'],
         final=r['state'],signal=f['signal'],resume_ranges=r['resume_ranges'],sha_s=d['target']['seconds'],
         sha256=d['target']['hashes'][0],partial_manifest=f['partial_sha256'],
         final_manifest=r['committed_sha256'],evidence=hashlib.sha256(path.read_bytes()).hexdigest()))

def main(raw, out, version, tags):
    assert __debug__ and tags and len(tags)==len(set(tags))
    table=collections.defaultdict(list)
    out.mkdir(parents=True,exist_ok=True)
    for tag in tags:
        root=raw/('rx-'+tag)
        snap=identity(raw,version,root)
        spec,=read(root/'groups.json')['groups']
        kind,n,series=spec.split(':')
        assert kind=='gb25'
        files=sorted(root.glob('gb25-?-?-*.json'))
        assert len(files)==int(n)*len(series.split(','))
        if tag.startswith('bare-default-supply-'):
            supply=read(root/'supply.json')
            assert supply['allocated']>0
            table['supply'].append(dict(tag=tag,allocated=supply['allocated'],
                before=supply['before']['avail'],after=supply['after']['avail'],
                before_units=supply['before']['free_2m_units'],after_units=supply['after']['free_2m_units']))
        table['batches'].append(dict(tag=tag,version=version,group=spec,network=snap,
                  start_end_match=True,clean=True))
        if tag.startswith('recover-'):
            for p in files:recovery(root,p,version,table)
            continue
        rows=[verify(root,p,version,table) for p in files]
        if int(n)%2==0:
            for i in range(0,int(n),2):
                order=lambda j:[a['mode'] for a in sorted(rows,key=lambda x:x['position']) if a['rep']==j]
                assert order(i)==order(i+1)[::-1]
        table['trials'].extend(rows)
        evaluate(tag,rows,table)
    assert len({x['payload'] for x in table['trials']})<=1
    if table['ticks']:table['intervals'].extend(trials_all(table))
    export(out,table)
    if table['ticks']:phase.run(raw,out)

if __name__=='__main__':
    main(Path(sys.argv[1]),Path(sys.argv[2]),sys.argv[3],sys.argv[4:])
