"""Audit CPNetFlux samples. One CSV row per completed and independently verified client."""
from pathlib import Path
import sys,json,csv,collections,statistics as st,hashlib
G=1<<30
def read(p):
    return json.loads(p.read_text())
def audit(root):
    assert __debug__ and read(root/'start.json')==read(root/'end.json')
    for h in '12':
        assert read(root/f'clean{h}.json')==dict(tmpfs=True)
    stamp=[p for p in root.glob('?????????.json') if (root.parent/(p.stem+'.id')).is_file()]
    assert len(stamp)==1 and read(stamp[0])==(root.parent/(stamp[0].stem+'.id')).read_text()
    rows=[]
    for f in sorted(root.glob('double-?-?-*.json')):
        r=read(f)
        s=str(r['src']); d=str(3-r['src']); c=r['result']; u=c['report']; t=u.get('file_timings',[])
        bare=root.name.startswith('rx-bare')
        pages=[z['mapped_write']['page_preparation'] for z in t]
        def pg(k):return sum(z[k] for z in pages)
        def tot(k):return sum(z[k] for z in t)
        def obs(k):return sum(z['range_observation'][k] for z in t)
        def delta(k,h=d):return r['after'][h][0][k]-r['before'][h][k]
        def cpu(k):return sum((z.get('receiver_cpu_observation') or {}).get(k,0) for z in t)
        n=r['bytes']; a=r['alg']; i=r['i']; b=r['after']
        assert n==16*G==u['bytes_transferred'] and u['result']=='pass'
        assert r['target']['hashes']==read(root/f'double-source-{s}.json')['hashes']
        assert u['actual_transport']=='v3' and u['data_transport']=='tcp' and u['checksum_algorithm']=='crc32c'
        assert u['connections']==u['file_parallelism']==8 and (bare or len(t)==(64 if a=='fine' else 32 if a.endswith(('flat','taper')) else 16))
        assert u['receiver_policy']['manifest_flush_interval_chunks']==16
        assert u['receiver_policy']['range_checkpoint_batch_chunks_effective']==256
        assert not u['resume'] and u['completed_files']==1 and u['automatic_tcp_download']
        assert all(len(b[h][1])==16 and not delta('oom_kill',h) for h in '12')
        assert all(z['data_local_address']=='192.168.100.'+d and z['data_peer_address']=='192.168.100.'+s for z in u['lane_endpoints'] if z['data_connections'])
        assert delta('tx_bytes',s)>=n and delta('rx_bytes')>=n
        if bare:
            assert not t and '--phase-timing' not in c['argv']
            assert 'CPNETFLUX_TMPFS_WINDOWS' not in c['mode_env']
            assert u['handoff_readv_bytes']==(n if d=='2' else 0)
            saves=boundaries=''
        else:
            assert all(z['mapped_write']['map_calls']==z['mapped_write']['unmap_calls'] and not z['mapped_write']['map_failures'] for z in t)
            assert sum(z['mapped_write']['direct_received_bytes'] for z in t)==n
            if a not in ('auto','off','inline','folio'):
                assert pg('collapsed_bytes')+pg('frame_bytes')==n and not pg('frame_failures')
            assert pg('collapse_attempts')==pg('collapsed_bytes')//2097152+pg('failures')
            saves=sum(z['range_observation']['manifest_save']['attempts'] for z in t)
            boundaries=obs('checkpoint_manifest_flush_calls')
            assert saves==boundaries+3
        tx=[x for x in b[s][1] if 59000<=x['local_port']<59016]
        assert len(tx)==8
        def net(k):return sum(x[k] for x in tx)
        ticks=collections.Counter()
        for z in t:
            assert not z['tmpfs_time_overflow'] and z['tmpfs_tick_ms']==50
            for q in z['tmpfs_time']:
                ticks[q['tick']]+=q['node0']+q['node1']+q['other']
        assert sum(ticks.values())==(0 if bare else n)
        vals=[ticks[k]*8/5e7 for k in range(max(ticks,default=-1)+1)]
        fast=run=longest=0
        for v in vals:
            run=run+50 if v>=90 else 0
            longest=max(run,longest)
            if run:fast+=50
        order=read(root/f'order-double-{s}-{i}.json')['order']
        res=c['client']; totalcpu=res['ru_stime']+res['ru_utime']
        assert abs(r['verified_seconds']-c['seconds']-r['target']['seconds'])<1e-6
        row=dict(build=stamp[0].stem,src=int(s),dst=int(d),rep=i,mode=a,position=order.index(a)+1,gbps=r['gbps'],seconds=c['seconds'],
            sha_s=r['target']['seconds'],with_sha_s=r['verified_seconds'],with_sha_gbps=n*8e-9/r['verified_seconds'],source_sha_s=read(root/f'double-source-{s}.json')['seconds'],
            cpu_gib=totalcpu/16,host_cpu_gib=delta('cpu')/16,tx_host_cpu_gib=delta('cpu',s)/16,softirq_s=delta('softirq'),
            faults=res['ru_minflt'],major=res['ru_majflt'],invol=res['ru_nivcsw'],vol=res['ru_nvcsw'],lane_cpu=tot('lane_thread_cpu_seconds'),worker_cpu=tot('receive_worker_cpu_seconds'),
            read_cpu=cpu('socket_read_cpu_seconds') or '',crc_cpu=cpu('crc_cpu_seconds') or '',entry_wait=obs('entry_lock_wait_seconds'),
            io_sum=tot('payload_io_seconds'),crc_sum=tot('checksum_seconds'),handoffs=tot('receive_handoffs'),stops=tot('receive_handoff_locality_stop_events'),
            n0_gib=tot('direct_node0_bytes')/G,coverage=pg('collapsed_bytes')*100/n,prep_cpu=pg('cpu_seconds'),prep_cpu_gib=pg('cpu_seconds')*G/pg('collapsed_bytes') if pg('collapsed_bytes') else '',
            prep_wall_sum=pg('prepare_seconds'),prep_wait_sum=pg('wait_seconds'),prep_failure=pg('failures'),errno='|'.join(map(str,sorted(set(z['collapse_errno'] for z in pages if z['collapse_errno'])))),
            retrans=net('retrans_total'),rebytes=net('bytes_retrans'),re_pct=net('bytes_retrans')*100/n,oob=delta('rx_out_of_buffer'),phy=delta('rx_discards_phy'),
            softnet=delta('softnet'),rwnd_pct=100*net('rwnd_limited_us')/net('busy_time_us'),swapped=delta('swapout')+delta('swapout',s),
            frame_gib=sum(z.get('frame_bytes',0) for z in pages)/G,
            saves=saves,boundaries=boundaries,fast_ms=fast,longest_ms=longest,peak250=max((sum(vals[k:k+5]) for k in range(len(vals))),default=0)/5,
            **{f'ms{j*500}':sum(vals[j*10:j*10+10])/10 if len(vals)>=(j+1)*10 else '' for j in range(4)},
            file=f.name,sha256=hashlib.sha256(f.read_bytes()).hexdigest())
        if bare:
            for k in ('lane_cpu worker_cpu entry_wait io_sum crc_sum handoffs stops n0_gib coverage prep_cpu '
                      'prep_wall_sum prep_wait_sum prep_failure frame_gib fast_ms longest_ms peak250').split():
                row[k]=''
            row['tail_ms']=''
        else:
            last={j:max(w['tick'] for z in t if z['channel_index']==j for w in z['tmpfs_time']) for j in range(8)}
            row['tail_ms']=50*(max(last.values())-min(last.values()))
        rows.append(row)
    for group in read(root/'groups.json')['groups']:
        _,reps,algs=group.split(':')
        assert len(rows)==int(reps)*len(algs.split(','))*(2 if read(root/'groups.json')['direction']=='both' else 1)
    return rows
def save(path,rows):
    with path.open('w') as f:
        w=csv.DictWriter(f,fieldnames=list(rows[0]),lineterminator='\n')
        w.writeheader();w.writerows(rows)
if __name__=='__main__':
    for name in sys.argv[1:]:
        root=Path(name)
        rows=audit(root)
        save(root/'verified.csv',rows)
        for key in sorted(set((r['dst'],r['mode']) for r in rows)):
            selected=[r for r in rows if (r['dst'],r['mode'])==key]
            print(key,len(selected),*[round(st.median(r[k] for r in selected),3) if selected[0][k]!='' else '-' for k in ('gbps','cpu_gib','coverage','rwnd_pct','longest_ms','oob','re_pct')])
