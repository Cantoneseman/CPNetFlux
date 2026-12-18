"""Phase and lane accounting. Keep the transition buckets out of steady sections."""
import csv,sys,statistics as st,collections
from pathlib import Path
from audit import audit,read,save
from timeline import join
from tail import tail
G=2**30
def analyze(root):
    campaign=root.name[3:]
    for row in audit(root):
        f=root/row['file']
        t=tail(f)
        series=join(root,row)
        event=read(f)
        report=event['result']['report']
        times=report['file_timings']
        dst=str(row['dst'])
        src=str(row['src'])
        part=collections.defaultdict(list)
        for s in series:
            stage=s['phase']
            if stage=='base':stage='bulk' if s['tick_ms']<t['first_end_ms'] else 'finish'
            elif stage=='late' and s['tick_ms']>=t['first_end_ms']:stage='finish'
            part[stage].append(s)
        common=dict(campaign=campaign,mode=row['mode'],rep=row['rep'],file=f.name)
        for stage,z in part.items():
            def total(k):return sum(r[k]for r in z)
            def med(k):return st.median(r[k]for r in z)
            phases.append(dict(**common,stage=stage,begin=z[0]['tick_ms'],duration=50*len(z),first_reject=series[0]['first_reject_ms'],
                gbps=st.mean(r['gbps'] for r in z),rq_mib=med('rq_mib'),small_wnd=med('small_rwnd'),
                rwnd_pct=100*total('limited_us')/max(1,total('busy_us')),
                **{k:total(k) for k in 'oob retrans rebytes net_rx softirq_jiffies squeeze softnet_drop alloc_err vm_fail vm_stall worker_minor span_lane_s read_lane_s crc_lane_s collapse_mib'.split()},
                active_q=med('active_rx_queues'),qmax_pct=med('max_rx_queue_pct'),max_soft_cpu=med('max_soft_cpu'),
                sync_ms=z[0]['sync_rtt_ms'],sample_rx_ms=med('rx_collect_ms'),sample_tx_ms=med('tx_collect_ms')))
        for i in range(8):
            lane=[a for a in times if a['channel_index']==i]
            key=f'lane{i}'
            ticks=[r['tick_ms']for r in series if r[key]>0]
            dur=(max(ticks)+50-min(ticks))*1e-3
            volume=sum(a['length']for a in lane)
            assert abs(sum(r[key]for r in series)*5e7/8-volume)<2
            endpoint=next(x for x in report['lane_endpoints'] if x['channel_index']==i and x['data_connections'])
            port=endpoint['data_peer_port']
            local=endpoint['data_local_port']
            tcp=next(x for x in event['after'][src][1] if x['local_port']==port and x['peer_port']==local)
            polls=[x for s in event['after'][dst][2] for x in s['tcp'] if x['peer_port']==port and x['local_port']==local]
            assert polls and tcp['busy_time_us']
            lanes.append(dict(**common,lane=i,napi=endpoint['tcp_last_incoming_napi_id'],last_cpu=endpoint['tcp_last_incoming_cpu'],samples=len(polls),
                rq_mib=st.median(x['rq'] for x in polls)/2**20,
                wnd_mib=st.median(x['rcv_wnd'] for x in polls)/2**20,
                rwnd_pct=100*tcp['rwnd_limited_us']/tcp['busy_time_us'],rebytes=tcp['bytes_retrans'],
                leases=len(lane),gib=volume/G,first=min(ticks),last=max(ticks),
                gbps=volume*8e-9/dur,first1500=sum(r[key] for r in series[:30])/30,
                node0=sum(a['direct_node0_bytes']for a in lane)/G,
                prep_cpu=sum(a['mapped_write']['page_preparation']['cpu_seconds']for a in lane),
                read_cpu=sum(a['receiver_cpu_observation']['socket_read_cpu_seconds']for a in lane),
                crc_cpu=sum(a['receiver_cpu_observation']['crc_cpu_seconds']for a in lane),
                lock_wait=sum(a['range_observation']['entry_lock_wait_seconds']for a in lane),
                pool_wait=sum(a['receive_pool_wait_seconds']for a in lane),stops=sum(a['receive_handoff_locality_stop_events'] for a in lane)))
phases=[];lanes=[]
for arg in sys.argv[2:]:analyze(Path(arg))
save(Path(sys.argv[1])/'phases.csv',phases)
save(Path(sys.argv[1])/'lanes.csv',lanes)
