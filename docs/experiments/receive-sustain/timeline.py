"""Join 50 ms socket/device snapshots to V3 monotonic completion ticks."""
import sys,collections,statistics as st
from pathlib import Path
from audit import read,save,audit
G=1<<30
def join(root,row):
    raw=read(root/row['file']);src=str(row['src']);dst=str(row['dst'])
    lanes=raw['result']['report']['file_timings']
    epoch=lanes[0]['tmpfs_origin_ns']
    assert epoch and all(t['tmpfs_origin_ns']==epoch for t in lanes)
    reject=[t['mapped_write']['page_preparation']['first_reject_ns'] for t in lanes]
    first=min((x-epoch for x in reject if x),default=None)
    rtt,off=raw['sync']
    def stamp(h,x):return ((x['at']+x['until'])/2-epoch+(int(dst)-int(h))*off)*1e-6
    rx=raw['after'][dst][2]; tx=raw['after'][src][2]
    def trace(h,events):
        prev={};out=[]
        for ev in events:
            for t in ev['tcp']:
                prev[t['socket_cookie']]=t
            out.append((stamp(h,ev),ev,{k:sum(t[k] for t in prev.values()) for k in ('retrans_total','bytes_retrans','busy_time_us','rwnd_limited_us')}))
        return out
    sx=trace(src,tx); dx=trace(dst,rx)
    slices=collections.defaultdict(list)
    collapse=collections.Counter()
    for lane in lanes:
        previous=0
        for w in lane['tmpfs_time']:
            assert w['collapsed_total']>=previous
            collapse[w['tick']]+=w['collapsed_total']-previous
            previous=w['collapsed_total']
            slices[w['tick']].append((lane['channel_index'],w))
    def nearest(series,at):return min(series,key=lambda w:abs(w[0]-at))
    rows=[]
    assert sum(collapse.values())==sum(l['mapped_write']['page_preparation']['collapsed_bytes'] for l in lanes)
    for k in range(max(slices)+1):
        tick=k*50
        start,r0,_=nearest(dx,tick); end,r1,_=nearest(dx,tick+50)
        ts,_,old=nearest(sx,tick); te,_,new=nearest(sx,tick+50)
        def delta(key):return new[key]-old[key]
        rates=[0.]*8
        for j,w in slices[k]:rates[j]+=sum(w[v] for v in ('node0','node1','other'))*8/5e7
        def sw(key):return sum(w[key] for _,w in slices[k])
        def qdelta(name):return r1['queues'][name]-r0['queues'][name]
        qs=[qdelta(n) for n in r1['queues'] if n.startswith('rx') and n.endswith('_bytes')]
        rows.append(dict(file=row['file'],dst=dst,mode=row['mode'],tick_ms=tick,first_reject_ms=round(first/1e6,3) if first else '',
            phase=('base' if first is None else 'early' if tick+50 < first*1e-6-50 else 'late' if tick>=first*1e-6+50 else 'edge'),
            gbps=sum(rates),**{f'lane{j}':v for j,v in enumerate(rates)},read_lane_s=sw('read_s'),crc_lane_s=sw('crc_s'),span_lane_s=sw('span_s'),
            worker_minor=sw('minor'),queue_peak_so_far=max((w['queue_peak_so_far'] for _,w in slices[k]),default=0),
            collapse_mib=collapse[k]/2**20,rx_mib=(r1['rx']-r0['rx'])/2**20,
            phy=qdelta('rx_discards_phy'),alloc_err=qdelta('rx_buff_alloc_err'),
            oob=qdelta('rx_out_of_buffer'),miss=r1['miss']-r0['miss'],net_rx=sum(r1['soft'])-sum(r0['soft']),
            max_soft_cpu=max(a-b for a,b in zip(r1['soft'],r0['soft'])),softnet_drop=r1['softnet'][0]-r0['softnet'][0],
            squeeze=r1['softnet'][1]-r0['softnet'][1],softirq_jiffies=r1['cpu'][6]-r0['cpu'][6],
            max_rx_queue_pct=100*max(qs)/max(1,sum(qs)),active_rx_queues=sum(n>1048576 for n in qs),
            rq_mib=sum(t['rq']for t in r1['tcp'])/2**20,small_rwnd=sum(t['rcv_wnd']<262144 for t in r1['tcp']),
            retrans=delta('retrans_total'),rebytes=delta('bytes_retrans'),limited_us=delta('rwnd_limited_us'),busy_us=delta('busy_time_us'),
            buddy0=r1['buddy'].get('0',''),buddy1=r1['buddy'].get('1',''),vm_collapse=r1['vm']['thp_collapse_alloc']-r0['vm']['thp_collapse_alloc'],
            vm_fail=r1['vm']['thp_collapse_alloc_failed']-r0['vm']['thp_collapse_alloc_failed'],vm_stall=r1['vm']['compact_stall']-r0['vm']['compact_stall'],
            tx_collect_ms=(nearest(sx,tick+50)[1]['end']-nearest(sx,tick+50)[1]['at'])/1e6,
            sync_rtt_ms=rtt/1e6,start_rx_ms=start,end_rx_ms=end,start_tx_ms=ts,end_tx_ms=te,rx_collect_ms=(r1['end']-r1['at'])/1e6))
    assert abs(sum(z['gbps'] for z in rows)*5e7/8-raw['bytes'])<2
    return rows
if __name__=='__main__':
    root=Path(sys.argv[1]); rows=[]
    for row in audit(root):
        trial=join(root,row)
        print(row['file'],round(row['gbps'],2),trial[0]['first_reject_ms'],row['oob'],row['retrans'],row['swapped'])
        for phase in ('base','early','edge','late'):
            part=[z for z in trial if z['phase']==phase]
            if not part:continue
            print(phase,len(part),'Gbps, rq, span, minor, OOB, retrans, rwnd%',round(st.mean(z['gbps']for z in part),1),round(st.median(z['rq_mib'] for z in part),2),*[round(sum(z[k]for z in part),3) for k in ('span_lane_s','worker_minor','oob','retrans')],round(100*sum(z['limited_us']for z in part)/max(1,sum(z['busy_us']for z in part)),2))
        rows.extend(trial)
    save(root/'timeline.csv',rows)
