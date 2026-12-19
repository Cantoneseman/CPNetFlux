"""Offline 3.7 verification. Run from repository root, with assertions enabled."""
import collections
import hashlib
import json
from pathlib import Path
import statistics as st
import sys
sys.path[:0]=['docs/experiments/tcp-adaptive/finish','docs/experiments/tcp-freeze']
from verify import identity, read, export, evaluate, recovery, program, SIZE, G, M

def verify_one(raw,root,path,version,tables):
    d=read(path)
    src,dst=str(d['src']),str(3-d['src'])
    alg=d['alg']
    k=d['k']
    n=d['bytes']
    scope=dict(tag=root.name[3:],k=k,dst=dst,src=src,mode=alg,rep=d['i'])
    c=d['result']
    r=c['report']
    p=r['tcp_download_plan']
    pol=r['receiver_policy']
    lanes=4 if alg=='four' else 8
    assert d['label']==path.stem and not c['rc'] and not c['profile']
    cmd=program(raw,version,scope['tag'],path.stem,src,dst)
    cmd[cmd.index('--source-dir')+1]=k
    if alg in ('explicit','four','standalone'):
        cmd+=['--connections',str(lanes),'--data-transport','tcp','--checksum','crc32c']
        if alg=='standalone':
            cmd=[str(raw/version/'bin/cpnetflux-tree-download-client'),*cmd[2:]]
    elif alg!='auto':
        cmd+=['--tcp-download-policy','compatible' if alg=='compat' else 'performance']
    assert c['argv']==cmd and not d['sender_env'] and not c['mode_env']
    assert not r.get('file_timings') and r['result']=='pass' and not r['failed_files']
    assert r['actual_transport']=='v3' and r['data_transport']=='tcp' and r['automatic_tcp_download']
    assert r['actual_file_scheduling']=='dynamic' and r['data_frame_logical_bytes']==262144
    assert r['connections']==r['file_parallelism']==r['data_connect_count']==lanes
    assert r['checksum_algorithm']=='crc32c' and r['compression_policy']=='off' and not r['resume']
    assert not r['control_tls_verified'] and not r['data_tls_verified'] and not r['fallback_reason']
    assert pol['manifest_flush_interval_chunks']==16 and pol['commit_sync_policy']=='none'
    assert pol['final_verify_policy_effective']==('full' if alg=='standalone' else 'verified_chunks')
    source=read(root/f'{k}-source-{src}.json')
    assert source['hashes']==d['target']['hashes'] and len(source['hashes'])==r['completed_files']
    assert n==r['bytes_transferred'] and p['collapsed_bytes']+p['noncollapsed_bytes']==n
    fast=alg!='compat' and n>lanes*16*M and r['completed_files']==1
    assert p['negotiated']==(('service-inline' if dst=='1' else 'taper-overlap6') if fast else 'compatible')
    assert p['policy']==dict(compat='compatible',performance='performance').get(alg,'auto')
    if fast:
        assert p['ranges']==lanes*(2 if n<lanes*128*M else 3 if n<lanes*256*M else 4)
        assert p['scheduled_bytes']==p['direct_bytes']==n and 0<p['split_data_bytes']<=n
        assert p['frame_backpressure_lanes']==lanes and p['max_notsent_lowat']==32768
        assert p['max_send_budget']==((524288 if dst=='1' else 393216) if p['bounded_send_lanes'] else 0)
        assert p['attempts']==p['collapsed_bytes']//(2*M)+p['failures']
        assert p['cached_ranges']>=p['packed_ranges']
        if alg!='standalone':assert p['packed_ranges']==p['ranges']
    else:
        assert not p['split_data_bytes'] and not p['scheduled_bytes'] and not p['attempts']
    if p['ranges'] and alg!='standalone':assert pol['range_checkpoint_batch_chunks_effective']==256
    assert p['handoff_bytes']==r['handoff_readv_bytes'] and p['handoff_bytes'] in (0,n)
    assert r['receive_handoff_interval_bytes']==(4*M if p['handoff_bytes'] else 0)
    assert p['ordinary_direct_bytes']+p['collapsed_bytes']==p['direct_bytes']
    a,b=d['before'],d['after']
    def delta(key,h=dst):return b[h][0][key]-a[h][key]
    for h in '12':
        route=read(root/'start.json')[h][f'ip route get 192.168.100.{3-int(h)} from 192.168.100.{h}'].splitlines()[0]
        assert 'dev eno17095np0' in route and len(b[h][1])==lanes*2 and not b[h][2]
        counts={key:delta(key,h) for key in ('tx_bytes','rx_bytes','rx_out_of_buffer','rx_discards_phy',
            'rx_crc_errors_phy','tx_errors_phy','tx_discards_phy','pswpin','swapout','oom_kill','softnet',
            'compact_stall','compact_fail','compact_success','thp_collapse_alloc','thp_collapse_alloc_failed')}
        assert min(counts.values())>=0 and not counts['oom_kill']
        entry=dict(**scope,host=h,route=route.split(' uid')[0],**counts)
        for name,obs in [('start',a[h]),('end',b[h][0])]:
            entry[name+'_available']=obs['avail']
            entry[name+'_space']=obs['free']
            for key,v in obs.get('quota',{}).items():entry[name+'_quota_'+key]=v
            for key,units in obs['free_2m_units'].items():entry[f'{name}_node{key}_2m']=units
            for node,mem in obs['nodes'].items():
                for key,v in mem.items():entry[f'{name}_{node}_{key}_kib']=v
        tables['links'].append(entry)
    assert delta('tx_bytes',src)>=n and delta('rx_bytes')>=n
    tx={(x['local_port'],x['peer_port']):x for x in b[src][1]}
    sessions=[]
    for e in r['lane_endpoints']:
        if not e['data_connections']:continue
        for kind in ('data','control'):
            assert e[kind+'_local_address']=='192.168.100.'+dst and e[kind+'_peer_address']=='192.168.100.'+src
        t=tx[e['data_peer_port'],e['data_local_port']]
        assert t not in sessions
        sessions.append(t)
        tables['flows'].append(dict(**scope,lane=e['channel_index'],acked=t['bytes_acked'],
            retrans=t['retrans_total'],rebytes=t['bytes_retrans'],busy_us=t['busy_time_us'],
            limited_us=t['rwnd_limited_us'],sndbuf_limited_us=t['sndbuf_limited_us']))
    def net(key):return sum(t[key] for t in sessions)
    assert len(sessions)==lanes and n<=net('bytes_acked')<n+64*M
    order=read(root/f"order-{k}-{src}-{d['i']}.json")
    assert abs(d['gbps']-n*8e-9/c['seconds'])<1e-6
    assert abs(d['verified_seconds']-c['seconds']-d['target']['seconds'])<1e-6
    u=c['client']
    tables['runtime'].append(dict(**scope,argv=' '.join(cmd),server_env='{}',client_env='{}',**pol))
    return dict(**scope,position=order['order'].index(alg)+1,seed=order['seed'],bytes=n,gbps=d['gbps'],
        seconds=c['seconds'],sha_s=d['target']['seconds'],with_sha_s=d['verified_seconds'],
        with_sha_gbps=n*8e-9/d['verified_seconds'],source_sha_s=source['seconds'],
        cpu_gib=(u['ru_utime']+u['ru_stime'])*G/n,host_cpu_gib=delta('cpu')*G/n,
        sender_host_cpu_gib=delta('cpu',src)*G/n,faults=u['ru_minflt'],major=u['ru_majflt'],
        rwnd_pct=100*net('rwnd_limited_us')/max(1,net('busy_time_us')),
        sndbuf_pct=100*net('sndbuf_limited_us')/max(1,net('busy_time_us')),
        retrans=net('retrans_total'),rebytes=net('bytes_retrans'),re_pct=net('bytes_retrans')*100/n,
        oob=delta('rx_out_of_buffer'),phy=delta('rx_discards_phy'),softirq=delta('softirq'),
        free_2m=sum(a[dst]['free_2m_units'].values()),compact_stall=delta('compact_stall'),
        compact_fail=delta('compact_fail'),compact_success=delta('compact_success'),
        swap=sum(delta(key,h) for h in '12' for key in ('pswpin','swapout')),
        coverage=100*p['collapsed_bytes']/n,ordinary=n-p['collapsed_bytes'],**p,
        payload=' '.join(source['hashes']),evidence=hashlib.sha256(path.read_bytes()).hexdigest())

def main(raw,out,version,tags):
    assert __debug__ and tags and len(tags)==len(set(tags))
    out.mkdir(parents=True,exist_ok=True)
    tables=collections.defaultdict(list)
    for tag in tags:
        root=raw/('rx-'+tag)
        snap=identity(raw,version,root)
        spec=read(root/'groups.json')
        tables['batches'].append(dict(tag=tag,version=version,snapshot=snap,**spec))
        if tag in ('bare-default-general-edge','bare-default-general-repro1'):
            item=root/'g25-1-0-auto.json'
            d=read(item)
            assert d['result']['rc'] and 'target' not in d
            tables['failed'].append(dict(tag=tag,bytes=d['bytes'],error=d['result']['failure'].strip(),
                before=d['before']['2']['free'],after=d['after']['2'][0]['free'],
                evidence=hashlib.sha256(item.read_bytes()).hexdigest()))
            if tag.endswith('repro1'):continue
        for group in spec['groups']:
            k,n,series=group.split(':')
            if tag=='bare-default-general-edge' and k in ('g25','odd'):
                # Original edge batch stopped at the 25 GiB quota failure.
                assert not list(root.glob(f'{k}-2-*-*.json'))
                continue
            for src in {'forward':'1','reverse':'2','both':'12'}[spec['direction']]:
                paths=sorted(root.glob(f'{k}-{src}-[0-9]*-*.json'))
                assert len(paths)==int(n)*len(series.split(','))
                if tag.startswith('recover-'):
                    for path in paths:recovery(root,path,version,tables)
                    continue
                rows=[verify_one(raw,root,path,version,tables) for path in paths]
                tables['trials'].extend(rows)
                if k=='gb25' and int(n)>=4 and set(series.split(','))=={'auto','performance','compat'}:
                    for i in range(0,int(n),2):
                        order=lambda r:[a['mode'] for a in sorted(rows,key=lambda x:x['position']) if a['rep']==r]
                        assert order(i)==order(i+1)[::-1]
                    evaluate(tag,rows,tables)
    export(out,tables)
    print('verified',len(tables['trials']),'recovered',len(tables['recovery']))
if __name__=='__main__':main(Path(sys.argv[1]),Path(sys.argv[2]),sys.argv[3],sys.argv[4:])
