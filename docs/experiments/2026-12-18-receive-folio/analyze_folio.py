"""Verify preserved evidence and report paired receive-side effects."""
import csv, json, hashlib, sys, statistics as st, math, collections
from pathlib import Path
root=Path(sys.argv[1]).resolve() if Path(sys.argv[1]).is_absolute() else Path(__file__).resolve().parent/'artifacts'/sys.argv[1]
def load(file):return json.loads((root/(file+'.json')).read_text())
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
parts=sorted(root.glob('double-?-?-*.json'))
full='--partial' not in sys.argv
if not __debug__:raise RuntimeError('checks require Python without -O')
if full:
    assert len(parts)==24
    assert load('start')==load('end')
    assert all(load('clean'+str(i))=={'tmpfs':True} for i in (1,2))
    assert load('61c034b41')==(root.parent/'61c034b41.id').read_text()
rows={}
for f in parts:
    v=load(f.stem)
    if 'target' not in v and not full:continue
    s=str(v['src']);d=str(3-v['src']);i=v['i'];alg=v['alg'];n=v['bytes']
    r=v['result'];p=r['report'];u=r['client'];t=p['file_timings']
    pages=[z['mapped_write']['page_preparation'] for z in t]
    prepared=alg=='folio'
    assert n==16*(1<<30) and v['target']['hashes']==load('double-source-'+s)['hashes']
    assert p['checksum_algorithm']=='crc32c' and p['actual_transport']=='v3' and p['data_transport']=='tcp'
    assert p['result']=='pass' and p['bytes_transferred']==n and p['connections']==p['file_parallelism']==8
    assert p['handoff_readv_bytes']==(n if d=='2' else 0) and p['receive_handoff_interval_bytes']==(4194304 if d=='2' else 0)
    assert p['automatic_tcp_download'] and p['automatic_tmpfs_handoff_enabled']
    e=dict(r['mode_env'])
    if prepared:assert e.pop('CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO')=='collapse2m'
    assert e=={'CPNETFLUX_TMPFS_WINDOWS':'1','CPNETFLUX_RECEIVER_PAGE_FAULT_PROFILE':'1'}
    def diff(h,key):return v['after'][h][0][key]-v['before'][h][key]
    def ev(h,key):return sum(z[key] or 0 for z in v['after'][h][1])
    def pg(key):return sum(z[key] for z in pages)
    def ts(key):return sum(z[key] for z in t)
    assert all(diff(h,'swapout')==diff(h,'oom_kill')==0 for h in '12')
    assert all(len(v['after'][h][1])==16 for h in '12')
    assert p['completed_files']==1 and len(t)==16
    assert sum(int(z['data_connections']) for z in p['lane_endpoints'])==8
    assert all(z['mapped_write']['map_failures']==0 and
               z['mapped_write']['map_calls']==z['mapped_write']['unmap_calls'] for z in t)
    assert all(z['data_local_address']=='192.168.100.'+d and z['data_peer_address']=='192.168.100.'+s
               for z in p['lane_endpoints'] if z['data_connections'])
    assert diff(s,'tx_bytes')>=n and diff(d,'rx_bytes')>=n
    assert sum(z['mapped_write']['direct_received_bytes'] for z in t)==n
    assert pg('collapsed_bytes')+pg('bypass_bytes')==n*prepared
    assert pg('collapse_attempts')==pg('collapsed_bytes')//2097152+pg('failures')
    assert all(z['collapse_errno'] in (0,11,12) for z in pages)
    assert all(z['mapped_write']['active_mapped_bytes']==0 for z in t)
    assert math.isclose(v['verified_seconds'],r['seconds']+v['target']['seconds'])
    ticks=collections.Counter()
    covered=collections.Counter()
    for z in t:
        assert not z['tmpfs_time_overflow'] and z['tmpfs_tick_ms']==50
        prefix=z['mapped_write']['page_preparation']['collapsed_bytes']
        for tick in z['tmpfs_time']:
            amount=tick['node0']+tick['node1']+tick['other']
            ticks[tick['tick']]+=amount
            covered[tick['tick']]+=min(prefix,amount)
            prefix-=min(prefix,amount)
        assert prefix==0
    assert sum(ticks.values())==n
    peak50ms=max(ticks.values())*8/5e7
    duration,first=max((sum(ticks[x] for x in range(i,i+5)),-i) for i in ticks)
    peak250ms=duration*8/25e7
    covered250=100*sum(covered[x] for x in range(-first,-first+5))/duration
    fast_count=sum(count*8/5e7>=90 for count in ticks.values())
    fast_gib=sum(count for count in ticks.values() if count*8/5e7>=90)/(1<<30)
    fast_folio_gib=sum(covered[x] for x,count in ticks.items() if count*8/5e7>=90)/(1<<30)
    best=run=0
    for x in range(min(ticks),max(ticks)+1):
        run=run+1 if ticks[x]*8/5e7>=90 else 0
        best=max(best,run)
    order=load('order-double-'+s+'-'+str(i))['order']
    row=dict(src=int(s),rep=i,algo=alg,position=order.index(alg)+1,
        gbps=v['gbps'],seconds=r['seconds'],sha_seconds=v['target']['seconds'],
        verified_seconds=v['verified_seconds'],verified_gbps=n*8e-9/v['verified_seconds'],
        cpu=u['ru_utime']+u['ru_stime'],sys=u['ru_stime'],user=u['ru_utime'],
        minor=u['ru_minflt'],major=u['ru_majflt'],switches=u['ru_nvcsw']+u['ru_nivcsw'],
        worker=ts('receive_worker_cpu_seconds'),lane=ts('lane_thread_cpu_seconds'),
        prep_cpu=pg('cpu_seconds'),prep_wait=pg('wait_seconds'),prep_time=pg('prepare_seconds'),
        prep_faults=pg('minor_faults'),waits=pg('waits'),batches=pg('batches'),
        coverage=pg('collapsed_bytes')*100/n,bypass_gib=pg('bypass_bytes')/(1<<30),
        success=pg('collapsed_bytes')//2097152,failed=pg('failures'),
        enomem=sum(z['collapse_errno']==12 for z in pages),eagain=sum(z['collapse_errno']==11 for z in pages),
        free_2m=sum(v['before'][d]['free_2m_units'].values()),
        free_gib=v['before'][d]['avail']/(1<<30),compact=diff(d,'compact_stall'),
        thp_ok=diff(d,'thp_collapse_alloc'),thp_fail=diff(d,'thp_collapse_alloc_failed'),
        peak50ms=peak50ms,peak250ms=peak250ms,covered250=covered250,fast_ticks=fast_count,
        longest_fast_ms=50*best,fast_gib=fast_gib,fast_folio_gib=fast_folio_gib,discards=diff(d,'rx_discards_phy'),
        src_crc=diff(s,'rx_crc_errors_phy'),tx_errors=diff(s,'tx_errors_phy'),src_oob=diff(s,'rx_out_of_buffer'),
        oob=diff(d,'rx_out_of_buffer'),drop=diff(d,'rx_dropped'),softnet=diff(d,'softnet'),
        crc=diff(d,'rx_crc_errors_phy'),rx_bytes=diff(d,'rx_bytes'),tx_bytes=diff(s,'tx_bytes'),
        rx_softirq=diff(d,'softirq'),tx_softirq=diff(s,'softirq'),
        retr=ev(s,'retrans_total'),retr_bytes=ev(s,'bytes_retrans'),rx_retr=ev(d,'retrans_total'),
        tx_events=len(v['after'][s][1]),rx_events=len(v['after'][d][1]),
        rwnd_pct=100*ev(s,'rwnd_limited_us')/max(1,ev(s,'busy_time_us')),
        n0=ts('direct_node0_bytes')/(1<<30),n1=ts('direct_node1_bytes')/(1<<30))
    key=int(s),i,alg
    assert key not in rows
    rows[key]=row
for s in [1,2]:
    matched=[(rows[s,i,'auto'],rows[s,i,'folio']) for i in range(6) if (s,i,'auto') in rows and (s,i,'folio') in rows]
    for a,b in matched:
        print(s,a['rep'],a['position'],*(round(row[k],3) for k in ('gbps','coverage','cpu','minor','oob','retr','verified_seconds') for row in (a,b)))
    if not matched:continue
    if full:assert len(matched)==6
    for key in ('gbps','seconds','verified_seconds','verified_gbps','cpu','sys','minor','coverage','prep_cpu','prep_wait','worker','lane','success','failed','oob','retr','retr_bytes','rx_retr','free_2m','compact','rx_softirq','rwnd_pct','peak50ms','peak250ms','covered250','longest_fast_ms','fast_gib','fast_folio_gib','discards'):
        a,b=zip(*[(x[key],y[key]) for x,y in matched])
        rel=[100*(y/x-1) for x,y in zip(a,b)] if all(a) else []
        print(s,key,*(round(st.median(x),4) for x in (a,b)),round(st.median(rel),2) if rel else '-',sum(y>x for x,y in zip(a,b)))
    print('system THP allocation counter mismatches vs success/ENOMEM',
          sum(x['success']!=x['thp_ok'] or x['enomem']!=x['thp_fail'] for pair in matched for x in pair))
if full:
    with (root/'samples.csv').open('w') as f:
        w=csv.DictWriter(f,fieldnames=next(iter(rows.values())).keys(),lineterminator='\n')
        w.writeheader()
        w.writerows(rows.values())
    with (root/'manifest.sha256').open('w') as f:
        for p in sorted(root.glob('*.json'))+[root/'samples.csv']:
            f.write(f'{sha(p)}  {p.name}\n')
    print('manifest',sha(root/'manifest.sha256'))
