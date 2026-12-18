"""Recheck evidence from absolute run paths, write paired tables in output directory."""
import sys, statistics as st, collections, hashlib
from pathlib import Path
from audit import audit,read,save

def report(out,roots):
    runs=[];groups=[];pairs=[];versions={}
    for root in roots:
        trials=audit(root)
        assert read(root/'start.json')==read(roots[0]/'start.json')
        assert not any(t['swapped'] for t in trials)
        assert len(set((t['dst'],t['rep'],t['mode']) for t in trials))==len(trials)
        label=root.name.removeprefix('rx-')
        version=trials[0]['build']
        stamp=root.parent/(version+'.id')
        identities=stamp.read_text().splitlines()
        versions[version]=dict(revision=identities[0],config=identities[1].split()[0],
            **{p:s for s,p in (line.split() for line in identities[-4:])},
            stamp=hashlib.sha256(stamp.read_bytes()).hexdigest())
        by=collections.defaultdict(list)
        for r in trials:
            doc=read(root/r['file'])
            d=str(r['dst']);s=str(r['src'])
            env=doc['result']['mode_env']
            mode=r['mode']
            large={'inline':'inline2m','both':'inline2m','fine':'inline2m',
                   'stripe':'stripe2m','split':'split2m','folio':'collapse2m'}
            assert env.get('CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO')==large.get(mode)
            assert env.get('CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME')==('populate' if mode in ('frame','both','fine','stripe','split') else None)
            assert not doc['result']['rc'] and len(doc['target']['hashes'])==1
            assert ('--phase-timing' in doc['result']['argv'])== (not label.startswith('bare-'))
            assert ('CPNETFLUX_RECEIVER_CPU_PROFILE' in env)==label.startswith('diag-')
            assert len([x for x in doc['result']['report']['lane_endpoints'] if x['data_connections']])==8
            a=doc['before'];b=doc['after']
            t=doc['result']['report'].get('file_timings',[])
            pg=[p['mapped_write']['page_preparation'] for p in t]
            def nodes(j):return sum(p['node'+j+'_samples'] for p in pg) if t else ''
            reject=[p.get('first_reject_ns',0) for p in pg if p.get('first_reject_ns',0)]
            orig=t[0].get('tmpfs_origin_ns',0) if t else 0
            # Lower bound on disagreement between the two *sample series*,
            # not a count of physical remote accesses. Only complete extents.
            r['placement_gap_gib']=''
            if t and all(x['length']==z['collapsed_bytes']==(z['node0_samples']+z['node1_samples'])*(2<<20)
                         and x['direct_node_other_bytes']==0 for x,z in zip(t,pg)):
                r['placement_gap_gib']=sum(abs(x['direct_node0_bytes']-z['node0_samples']*(2<<20))
                                           for x,z in zip(t,pg))/(1<<30)
            r.update(node0_samples=nodes('0'),node1_samples=nodes('1'),
                targets='|'.join(map(str,sorted(set(p['receive_preferred_node']for p in t)))),
                reject_ms=(min(reject)-orig)/1e6 if reject and orig else '',
                tx_bytes=b[s][0]['tx_bytes']-a[s]['tx_bytes'],rx_bytes=b[d][0]['rx_bytes']-a[d]['rx_bytes'],
                rx_crc=b[d][0]['rx_crc_errors_phy']-a[d]['rx_crc_errors_phy'],
                swapin=sum(b[h][0]['pswpin']-a[h]['pswpin'] for h in '12'),
                payload_sha256=doc['target']['hashes'][0].split(':')[-1])
            for j in '01':
                for when,stats in [('start',a[d]),('end',b[d][0])]:
                    r[f'free{j}_{when}']=stats['free_2m_units'].get(j,'')
            by[r['dst'],r['mode']].append(r)
            runs.append(dict(campaign=label,**r))
        for (d,m),items in sorted(by.items()):
            speeds=[r['gbps'] for r in items]
            med=dict(campaign=label,dst=d,mode=m,count=len(items),minimum=min(speeds),maximum=max(speeds),
                     stdev=st.stdev(speeds) if len(speeds)>1 else '',oob_total=sum(r['oob']for r in items),
                     segments_total=sum(r['retrans']for r in items),rebytes_total=sum(r['rebytes']for r in items),
                     re_pct_total=sum(r['rebytes']for r in items)*100/(len(items)*16*(1<<30)))
            for k in ('gbps seconds cpu_gib tx_host_cpu_gib host_cpu_gib softirq_s faults major coverage prep_cpu_gib '
                      'prep_wait_sum entry_wait n0_gib tail_ms saves rwnd_pct oob retrans re_pct ms0 ms500 ms1000 ms1500 '
                      'fast_ms longest_ms peak250 source_sha_s sha_s with_sha_s with_sha_gbps').split():
                vals=[r[k]for r in items if r[k]!='']
                med[k]=st.median(vals) if vals else ''
                if k.startswith('ms'):med[k+'_n']=len(vals)
            groups.append(med)
            if len(items)<2:continue
            for base in ('auto','inline','both'):
                if (d,base) not in by or m==base or base=='inline' and m!='both' or base=='both' and m not in ('split','stripe','fine'):continue
                control={r['rep']:r for r in by[d,base]}
                for r in items:
                    b=control[r['rep']]
                    pairs.append(dict(campaign=label,dst=d,control=base,variant=m,rep=r['rep'],
                        order='AB' if b['position']<r['position'] else 'BA',baseline=b['gbps'],test=r['gbps'],
                        pct_change=(r['gbps']/b['gbps']-1)*100,
                        **{k+'_diff':r[k]-b[k] for k in ('gbps','cpu_gib','faults','oob','re_pct','with_sha_s')},
                        swapout=r['swapped']+b['swapped']))
    assert len(set(r['payload_sha256'] for r in runs))==1
    assert len(set(r['config'] for r in versions.values()))==1
    for name,rows in [('trials',runs),('medians',groups),('pairs',pairs),('builds',list(versions.values()))]:
        save(out/(name+'.csv'),rows)
    print(len(runs),'verified',len(pairs),'pairs',len(groups),'groups')
    print('sums',[(k,sum(r[k] for r in runs))for k in ('swapped','swapin','major','rx_crc','phy','softnet')])
if __name__=='__main__':
    report(Path(sys.argv[1]),[Path(x)for x in sys.argv[2:]])
