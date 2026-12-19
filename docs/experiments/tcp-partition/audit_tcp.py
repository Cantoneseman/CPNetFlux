"""Verify CPNetFlux V3 25 GB balanced experiments and keep per-transfer evidence."""
from pathlib import Path
import sys, collections, statistics as st, hashlib,csv
sys.path[:0]=['docs/experiments/tcp-cost','docs/experiments/receive-capacity']
from audit_cost import lane_phases,read,save,SIZE,G,M
from timeline import join
from cycles import profile
from measure import counters

def analyze(root,path,links,flows,ticks,phases):
    x=read(path)
    mode=x['alg']
    src=str(x['src'])
    dst=str(3-int(src))
    name=root.name[3:]
    prof=not name.startswith('bare-')
    assert x['label']==path.stem and x['k']=='gb25' and x['bytes']==SIZE
    trial=mode.partition('packed')[0]
    path_mode=mode.removeprefix(trial) if mode!='auto' else mode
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
    assert env.get('CPNETFLUX_EXPERIMENTAL_RX_TRIAL','')==('overlap6' if 'stripe' in path_mode else '')
    ingress=trial.startswith('ingress')
    trial=trial.removeprefix('ingress')
    group=trial.startswith('group')
    trial=trial.removeprefix('group')
    assert env.get('CPNETFLUX_EXPERIMENTAL_RX_ORDINARY_GROUP')==('1' if group else None)
    if group:
        samples=result['group']
        assert sorted(int(r[0]) for r in samples)==list(range(1,33))
        assert all(len(r)==11 and 0<=int(r[9])<=2 and 0<=int(r[8])<=2 for r in samples)
        assert len({r[4] for r in samples if int(r[4])>=0})<=1
        assert sum(int(r[2]) for r in samples)==sum(r[6] for r in result['counts'])
    assert env.get('CPNETFLUX_EXPERIMENTAL_RX_INGRESS')==('1' if ingress else None)
    if ingress:
        assert sorted(r[0] for r in result['ingress'])==list(range(1,33))
        assert all(len(r)==11 and 0<=r[7]<=4 and 0<=r[8]<=2 and r[5]>=r[6]+r[7] for r in result['ingress'])
    assert env.get('CPNETFLUX_EXPERIMENTAL_RX_TAIL')==(trial if trial in ('sync','block','interleave','local','gate') else None)
    assert env.get('CPNETFLUX_EXPERIMENTAL_PACKED_CHECKPOINT')==('1' if mode!='auto' else None)
    for k,arms in [('DRAIN',('joint','drain')),('BLEND',('joint','blend')),('CONSUMER',('joint','place','reserve')),('BUDGET',('reserve',))]:
        assert env.get('CPNETFLUX_EXPERIMENTAL_RX_'+k)==('1' if trial in arms else None)
    assert bool(x.get('delivery'))==(trial=='ack')
    assert ('--phase-timing' in result['argv'])==prof and bool(times)==prof
    grid = name.startswith(('imc-grid','diag-grid'))
    assert (env.get('CPNETFLUX_RECEIVER_PLACEMENT_PROFILE')=='1')==grid
    assert (env.get('CPNETFLUX_RECEIVER_CPU_PROFILE')=='1')==(prof and (grid or not name.startswith('imc')))
    assert result['profile']==name.startswith('perf')
    assert abs(x['gbps']-SIZE*8e-9/result['seconds'])<1e-6
    assert abs(x['verified_seconds']-result['seconds']-x['target']['seconds'])<1e-6
    assert delta('tx_bytes',src)>=SIZE and delta('rx_bytes')>=SIZE
    common=dict(tag=name,src=src,dst=dst,rep=x['i'],mode=mode)
    orders=read(root/f"order-gb25-{src}-{x['i']}.json")
    snap=read(root/'start.json')
    for h in ('1','2'):
        assert bool(after[h][2])==name.startswith('diag-') and len(after[h][1])==16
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
    assert len(set((t['local_port'],t['peer_port']) for t in sessions))==8 and SIZE<=net('bytes_acked')<SIZE+64*M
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
    pure=mode=='auto' and name.startswith('bare-freeze')
    if pure:
        assert not env and not x['layout'] and not x['service'] and not x['forecast']
        assert 'counts' not in result and not times and not x['delivery']
        assert '--connections' not in result['argv'] and report['automatic_tmpfs_handoff_enabled']
    pages=result.get('counts',[])
    assert pure or sum(w[1] for w in pages)==SIZE and sorted(w[0] for w in pages)==list(range(1,17 if mode=='auto' else 33))
    assert mode=='auto' or all(w[2]==w[3]//(2*M)+w[4] and w[1]==w[3]+w[5] and w[6]==w[5] and w[7]==0 for w in pages)
    p=lambda j:sum(w[j] for w in pages)
    row.update(attempts=p(2),coverage=100*p(3)/SIZE,collapsed=p(3),rejects=p(4),ordinary=SIZE-p(3),
               frame_prepare=p(6),compact_stall=delta('compact_stall'),compact_success=delta('compact_success'),
               compact_fail=delta('compact_fail'),host_fail=delta('thp_collapse_alloc_failed'))
    if pure:
        for field in ('attempts','coverage','collapsed','rejects','ordinary','frame_prepare'):
            row[field]=''
    for host in '12':
        for when,hh in [('pre',before[host]),('post',after[host][0])]:
            for key in ('numa_hint_faults','numa_hint_faults_local','numa_pages_migrated','pgmigrate_success','pgmigrate_fail'):
                if key in hh:row[f'r{host}_delta_{key}']=delta(key,host)
            for node,units in hh['free_2m_units'].items():
                row[f'r{host}_n{node}_{when}_2m']=units
            for node,mem in hh['nodes'].items():
                for k,b in mem.items():
                    row[f'r{host}_{node}_{when}_{k}']=b
    if prof and (grid or not name.startswith('imc')):
        for k in ('header','direct','buffered','crc','state','lease'):
            row[k+'_gib']=sum(t['receiver_cpu_observation'][k+'_cpu_seconds'] for t in times)*G/SIZE
        for k in ('data_scatter_calls','header_recv_calls','data_short'):
            row[k]=sum(t['receiver_cpu_observation'][k] for t in times)
        for k in ('ordinary_cpu','ordinary_wait','ordinary_wall','wait_seconds','cpu_seconds','prepare_seconds',
                  'probe_starts','feedback_frames','feedback_samples','adjustments','samples','preferred_batches'):
            row[k]=tot(k)
        for k in ('host_loss_windows','host_known_windows','scarce_windows','low_window','backlog','incoming_reordered','redirected_batches','node0_samples','node1_samples',
                  'feedback_backlog','feedback_changes','inline_batches','ahead_batches'):
            row[k]=sum(t['mapped_write']['page_preparation'].get(k,0) for t in times)
        row['prep_gib']=tot('cpu_seconds')*G/SIZE
    if not name.startswith("diag-"):
        return row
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
    for tick in trace:
        tick['active']=sum(tick[f'lane{i}']>0 for i in range(8))
        tick['interval']=tick['tick_ms']//1000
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




def replay(row,x):
    ticks=[dict(tick_ms=k*50,phase='signal') for k in range(5,14)]
    values=[]
    for u in lane_phases(row,x,ticks):
        leases=sorted((t for t in x['result']['report']['file_timings'] if t['channel_index']==u['lane']),
                      key=lambda t:t['tmpfs_time'][0]['tick'])
        if len(leases)<2 or leases[0]['tmpfs_time'][-1]['tick']<14 or not u['acked']:
            continue
        w=leases[1]['tmpfs_progress']
        if len(w)<2 or not all(sum(a[k] for k in ('node0','node1','other'))==64*M for a in w[:2]):
            continue
        u.update(rep=row['rep'],completed=leases[0]['length']*8e-9/leases[0]['wall_seconds'],
                 ack_gbps=u['acked']*8/450e6,next_gbps=64*M*8e-9/(w[1]['elapsed']-w[0]['elapsed']))
        values.append(u)
    if len(values)!=8:return []
    for v in values:
        for k in ('completed','ack_gbps','gbps','next_gbps'):
            v['slow_'+k]=int(sum(x[k]>1.15*v[k] for x in values)>=3)
        v['both']=v['slow_completed']*v['slow_ack_gbps']
        v['confirm']=v['both']*v['slow_gbps']
    return values

def export(out,group):
    for name,rs in group.items():
        if not rs:continue
        keys=dict.fromkeys(k for v in rs for k in v)
        with (out/(name+'.csv')).open('w') as f:
            w=csv.DictWriter(f,fieldnames=list(keys),lineterminator='\n')
            w.writeheader()
            w.writerows(rs)

def trials_all(group):
    series=collections.defaultdict(list)
    for z in group['ticks']:series[z['tag'],z['rep'],z['mode'],z['interval']].append(z)
    for (tag,rep,mode,interval),z in series.items():
        total=lambda k:sum(v[k] for v in z)
        med=lambda k:st.median(v[k] for v in z)
        yield dict(tag=tag,rep=rep,mode=mode,second=interval,ms=50*len(z),active=med('active'),
                   gbps=total('gbps')/len(z),rq_mib=med('rq_mib'),rwnd_pct=100*total('limited_us')/max(1,total('busy_us')),
                   **{k:total(k) for k in ['oob','phy','rebytes','retrans','squeeze','softnet_drop','softirq_jiffies',
                                               'span_lane_s','read_lane_s','crc_lane_s','worker_minor','collapse_mib']},
                   **{k:med(k) for k in ['max_rx_queue_pct','queue_peak_so_far','rx_collect_ms','sync_rtt_ms']})

def main(raw,out,version,tags):
    assert __debug__ and len(set(tags))==len(tags)
    out.mkdir(parents=True,exist_ok=True)
    group=collections.defaultdict(list)
    for tag in tags:
        root=raw/('rx-'+tag)
        assert read(root/'start.json')==read(root/'end.json')
        for h in '12':assert read(root/f'clean{h}.json')==dict(tmpfs=True)
        stamp=read(root/(version+'.json'))
        assert stamp==(raw/(version+'.id')).read_text() and stamp.startswith(version)
        spec,=read(root/'groups.json')['groups']
        kind,n,algs=spec.split(':')
        arms=algs.split(',')
        assert kind=='gb25'
        trials=[]
        for p in sorted(root.glob('gb25-?-?-*.json')):
            row=analyze(root,p,group['links'],group['flows'],group['ticks'],group['phases'])
            trials.append(row)
            group['trials'].append(row)
            if tag.startswith('diag-'):
                group['replay'].extend(replay(row,read(p)))
            if tag.startswith('perfcycles'):
                bins,leaves=profile(p.resolve().with_suffix('.data'),row['dst'])
                for name,values in [('cycles',bins),('symbols',leaves)]:
                    for k,v in values.most_common():
                        group[name].append(dict(tag=tag,mode=row['mode'],item=k,samples=v,total=sum(values.values()),pct=100*v/sum(values.values())))
        assert len(trials)==len(arms)*int(n)
        for mode in arms:
            samples=sorted((v for v in trials if v['mode']==mode),key=lambda x:x['rep'])
            assert [r['rep'] for r in samples]==list(range(int(n)))
            metrics='gbps seconds sha_s with_sha_s cpu_gib faults coverage rejects ordinary free_2m rwnd_pct retrans re_pct oob phy compact_stall prep_gib header_gib direct_gib crc_gib state_gib lease_gib early1 second1 third1 tail_ms longest_ms peak250'.split()
            base=dict(tag=tag,mode=mode,n=len(samples))
            summary=dict(**base,minimum=min(r['gbps'] for r in samples),maximum=max(r['gbps'] for r in samples),
                         sd=st.stdev(r['gbps'] for r in samples) if len(samples)>1 else '')
            for k in metrics:
                vals=[r[k] for r in samples if k in r and r[k]!='']
                if vals:summary[k]=st.median(vals)
            for k in ('oob','phy','rebytes','retrans','swap','major'):
                summary[k+'_total']=sum(r[k] for r in samples)
            summary['retrans_pct']=summary['rebytes_total']*100/(SIZE*len(samples))
            group['summary'].append(summary)
            print(tag,mode,*[round(summary[k],4) for k in 'gbps cpu_gib coverage oob_total retrans_pct prep_gib direct_gib'.split() if k in summary])
            for ref in arms[:2]:
                if mode==ref:continue
                refs=sorted((v for v in trials if v['mode']==ref),key=lambda x:x['rep'])
                lead=0
                for a,b in zip(samples,refs):
                    assert a['rep']==b['rep']
                    lead+=a['position']<b['position']
                    group['pairs'].append(dict(**base,rep=a['rep'],ref=ref,first=a['position']<b['position'],
                        **{k:a[k]-b[k] for k in metrics if k in a and a[k]!='' and b[k]!=''}))
                if tag.startswith('bare'):assert lead*2==len(samples)
    for dst in '12':
        part=[v for v in group['replay'] if v['dst']==dst and v['mode']!='auto']
        for field in ('slow_completed','slow_ack_gbps','slow_gbps','both','confirm'):
            selected=[r for r in part if r[field]]
            if selected:
                group['predict'].append(dict(dst=dst,signal=field,lanes=len(part),flag=len(selected),
                    hits=sum(r['slow_next_gbps'] for r in selected),actual=sum(r['slow_next_gbps'] for r in part)))
    for v in trials_all(group):
        group['intervals'].append(v)
    export(out,group)
if __name__=='__main__':
    main(Path(sys.argv[1]),Path(sys.argv[2]),sys.argv[3],sys.argv[4:])
