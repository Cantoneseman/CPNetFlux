"""Audit each trial, record valid pairings and resource costs."""
import statistics as st,sys,json,csv,collections,hashlib
from pathlib import Path
sys.path.insert(0,str(Path('docs/experiments/receive-sustain')))
from audit import audit,save,read
from tail import tail
def rows(root):
    name=root.name[3:]
    for r in audit(root):
        m=r['mode']
        doc=read(root/r['file'])
        c=doc['result']
        t=c['report'].get('file_timings',[])
        assert c['rc']==0 and len([x for x in c['report']['lane_endpoints']if x['data_connections']])==8
        assert c['report']['data_frame_logical_bytes']==262144
        assert all(x['control_local_address']=='192.168.100.'+str(r['dst']) and
                   x['control_peer_address']=='192.168.100.'+str(r['src'])
                   for x in c['report']['lane_endpoints'] if x['data_connections'])
        assert doc['target']['hashes'][0]==('f00000:c31170af63959396ec946fbb94881d428df8ed1ebcf15ef83dc27359daf1adac')
        assert len(doc['target']['hashes'])==1
        env=c['mode_env']
        assert c['report']['receive_handoff_interval_bytes']==(4194304 if r['dst']==2 else 0)
        if name.startswith('bare-'):
            assert not c['profile'] and not c.get('imc')
            assert not any(doc['after'][h][2] for h in '12')
            assert not t and '--phase-timing' not in c['argv']
            assert not any(k in env for k in ('CPNETFLUX_TMPFS_WINDOWS','CPNETFLUX_RECEIVER_CPU_PROFILE','CPNETFLUX_RECEIVER_PAGE_FAULT_PROFILE'))
        layout=doc.get('layout','')
        if layout:
            assert m.endswith(layout)
            if t:
                expected=[512]*32 if layout=='flat' else [1280]*8+[512]*8+[128]*16
                plan=sorted(t,key=lambda x:x['range_id'])
                assert [x['length']for x in plan]==[n<<20 for n in expected]
                assert all(x['offset']==sum(expected[:i])<<20 for i,x in enumerate(plan))
        assert not doc['result']['report']['buffered_tmpfs_bytes']
        arm=m.removesuffix(layout) or 'both'
        packed=arm.startswith('packed')
        assert env.get('CPNETFLUX_EXPERIMENTAL_PACKED_CHECKPOINT')==('1' if packed else None)
        arm=arm.removeprefix('packed')
        assert doc.get('service',False)==arm.startswith('smart')
        assert doc.get('forecast',False)==arm.startswith('forecast')
        arm=arm.removeprefix('smart').removeprefix('forecast') or 'both'
        expected=('wait' if arm=='swait' else arm) if arm in ('range','match','wait','swait','retry','pressure') else None
        for trial in ('bridgeflow','overlapflow','flow','bridge','batch','overlap'):
            if arm.startswith(trial):
                expected=trial
                arm=arm.removeprefix(trial) or 'both'
                break
        assert env.get('CPNETFLUX_EXPERIMENTAL_RX_TRIAL')==expected
        assert env.get('CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO')==(None if arm=='auto' else 'stripe2m' if arm in ('swait','stripe') else 'inline2m')
        assert env.get('CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME')==('populate' if arm!='auto' else None)
        if name.startswith('perfcycles-'):assert c['profile']
        if name.startswith(('imc-','perfcycles-')):
            for k in 'cpu_gib faults major invol vol'.split():r[k]=''
        d=str(r['dst'])
        endpoints=[x for x in c['report']['lane_endpoints'] if x['data_connections']]
        ports={(x['local_port'],x['peer_port']):x for x in doc['after'][str(r['src'])][1]}
        def napi(x):return x['tcp_last_incoming_napi_id']
        counts=collections.Counter(map(napi,endpoints))
        assert min(counts)>0
        def rebytes(x):return ports[x['data_peer_port'],x['data_local_port']]['bytes_retrans']
        assert sum(map(rebytes,endpoints))==r['rebytes']
        shared=[x for x in endpoints if counts[napi(x)]>1]
        r.update(napi_count=len(counts),napi_peak=max(counts.values()),shared=len(shared),
                 shared_rebytes=sum(map(rebytes,shared)))
        def delta(h,k):return doc['after'][h][0][k]-doc['before'][h][k]
        if t:
            details=[x['range_observation']['manifest_save'] for x in t]
            assert all(x['attempts']==x['publish_successes'] and not x['failures'] for x in details)
        r.update(host_collapse=delta(d,'thp_collapse_alloc'),
                 host_fail=delta(d,'thp_collapse_alloc_failed'),host_compact=delta(d,'compact_stall'),
                 save_s=sum(x['save_seconds']for x in details) if t else '',
                 save_mib=sum(x['serialized_bytes']for x in details)/(1<<20) if t else '',
                 pool_wait=sum(x['receive_pool_wait_seconds']for x in t) if t else '',
                 cpu_share=100*r['prep_cpu']/(16*r['cpu_gib']) if t and r['cpu_gib'] else '',
                 med_lane_lease_count=st.median(sum(x['channel_index']==i for x in t)for i in range(8)) if t else '',
                 campaign=name,payload=doc['target']['hashes'][0],rxc=delta(d,'rx_crc_errors_phy'),swapin=sum(delta(h,'pswpin') for h in '12'),
                 tx=delta(str(r['src']),'tx_bytes'),rx=delta(d,'rx_bytes'),ranges=len(t)or'',
                 start_free=str(doc['before'][d]['free_2m_units']),end_free=str(doc['after'][d][0]['free_2m_units']))
        for k in ('probe_starts','adjustments','samples','incoming_reordered','backlog','low_window','node0_samples','node1_samples'):
            r[k]=sum(x['mapped_write']['page_preparation'][k] for x in t)if t else ''
        r['gap_gib']=''
        if t and r['coverage']==100 and r['node0_samples']+r['node1_samples']==8192:
            r['gap_gib']=sum(abs(x['direct_node0_bytes']-x['mapped_write']['page_preparation']['node0_samples']*(2<<20))for x in t)/(1<<30)
        r['leased_by_lane']=' '.join(str(sum(x['channel_index']==i for x in t)) for i in range(8)) if t else ''
        tr=tail(root/r['file']) if t else {}
        for k in ('first1500','remaining_gib','interior_gbps','tail_active','modeled_ms'):
            r[k]=tr.get(k,'')
        yield r
def merge(roots,out):
    trials=[];groups=[];pairs=[];identities={}
    for root in roots:
        data=list(rows(root))
        trials+=data
        if root.name.startswith(('rx-bare-next','rx-bare-dispatch')):
            expected=read(root/'groups.json')['groups'][0].split(':')[-1].split(',')
            assert len(data)==16
            for key in expected:
                selected=[r for r in data if r['mode']==key]
                assert sorted(r['position'] for r in selected)==[1,2,3,4]
                for other in expected:
                    if other==key:continue
                    pos={r['rep']:r['position']for r in data if r['mode']==other}
                    assert sum(pos[r['rep']]<r['position'] for r in selected)==2
        assert read(root/'start.json')==read(roots[0]/'start.json')
        version=data[0]['build']
        stamp=(root.parent/(version+'.id')).read_text()
        identities[version]=dict(revision=stamp.splitlines()[0],config=stamp.splitlines()[1].split()[0],
            stamp=hashlib.sha256(stamp.encode()).hexdigest(),**{k:v for v,k in (s.split() for s in stamp.splitlines()[-4:])})
        by=collections.defaultdict(dict)
        for r in data:
            key=r['dst'],r['mode']
            assert r['rep'] not in by[key]
            by[key][r['rep']]=r
        for (d,m),lookup in sorted(by.items()):
            a=list(lookup.values())
            keys='gbps seconds cpu_gib faults coverage prep_cpu_gib prep_wait_sum n0_gib gap_gib entry_wait rwnd_pct oob retrans re_pct ms0 ms500 ms1000 first1500 ms1500 longest_ms fast_ms peak250 tail_ms tail_active remaining_gib interior_gbps saves with_sha_s with_sha_gbps sha_s'.split()
            b=[r['gbps']for r in a]
            g=dict(campaign=a[0]['campaign'],dst=d,mode=m,n=len(b),minimum=min(b),maximum=max(b),sd=st.stdev(b)if len(b)>1 else '')
            for k in keys:
                nums=[z[k] for z in a if z[k]!='']
                g[k]=st.median(nums) if nums else ''
            for k in ('retrans','rebytes','oob','phy','swapped','swapin','adjustments','probe_starts'):
                g[k+'_sum']=sum(z[k] for z in a) if all(z[k]!='' for z in a) else ''
            g['pct_all']=100*g['rebytes_sum']/(16*len(b)*(1<<30))
            groups.append(g)
            base=['auto','stripe' if d==2 else 'both']
            if 'transition' in a[0]['campaign']:
                base=['packedstripetaper' if d==2 else 'packedsmarttaper']
            if 'dispatch' in a[0]['campaign']:
                tail='stripetaper' if d==2 else 'taper'
                base=[tail]
                if m=='packedsmart'+tail:base.extend(['smart'+tail,'packed'+tail])
            if m=='match':base.append('range')
            if m=='matchtaper':base.extend(['match','stripetaper'])
            if m.endswith('taper'):base.extend([m[:-5]+'flat',m[:-5]or'both'])
            for ctrl in dict.fromkeys(base):
                if (d,ctrl)not in by or ctrl==m or m=='auto':continue
                for i,z in lookup.items():
                    old=by[d,ctrl][i]
                    pairs.append(dict(campaign=z['campaign'],dst=d,rep=i,control=ctrl,mode=m,order='AB' if old['position']<z['position'] else 'BA',
                        base=old['gbps'],test=z['gbps'],pct=100*(z['gbps']/old['gbps']-1),
                        **{k+'_diff':z[k]-old[k] if z[k]!='' and old[k]!='' else '' for k in
                           ('gbps','cpu_gib','oob','re_pct','rwnd_pct','tail_ms','saves','with_sha_s')},
                        swapout=old['swapped']+z['swapped']))
    assert len(set(z['config']for z in identities.values()))==1
    assert len(set(z['payload']for z in trials))==1
    strata=[]
    for d in (1,2):
        cohort=[r for r in trials if r['dst']==d and r['campaign'].startswith('bare-next') and r['mode']!='auto']
        for n in sorted(set(z['napi_count'] for z in cohort)):
            a=[z for z in cohort if z['napi_count']==n]
            shared=sum(z['shared_rebytes'] for z in a)
            total=sum(z['rebytes'] for z in a)
            strata.append(dict(dst=d,napi_count=n,trials=len(a),flows=len(a)*8,
                sharing=sum(z['shared'] for z in a),shared_rebytes=shared,rebytes=total,
                fraction_pct=100*shared/max(1,total),oob_median=st.median(z['oob'] for z in a),
                oob_min=min(z['oob']for z in a),oob_max=max(z['oob']for z in a),
                arms=' '.join(z['file'] for z in a)))
    if strata:save(out/'napi.csv',strata)
    for name,items in [('trials',trials),('groups',groups),('pairs',pairs),('builds',list(identities.values()))]:
        if items:save(out/(name+'.csv'),items)
    print('verified',len(trials),'pairs',len(pairs),'sums',[(k,sum(z[k]for z in trials))for k in ('swapped','swapin','rxc','phy','softnet')])
if __name__=='__main__':
    merge([Path(p) for p in sys.argv[2:]],Path(sys.argv[1]))
