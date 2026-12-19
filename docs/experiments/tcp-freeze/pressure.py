"""Summarize independent R1 batches. OOB is a host counter, never apportioned to flows."""
from pathlib import Path
import sys,csv,statistics as st
from collections import defaultdict
sys.path.insert(0,'docs/experiments/tcp-partition')
from audit_tcp import export,SIZE

def run(out):
    def rows(f):
        return list(csv.DictReader((out/(f+'.csv')).open()))
    def med(v,k):
        values=[float(q[k]) for q in v if q[k]!='']
        return st.median(values) if values else ''
    def total(v,k):
        return sum(int(q[k]) for q in v)
    summary=[]
    times=rows('tail')
    for tag,mode in sorted(set((v['tag'],v['mode']) for v in times)):
        def group(name):
            return [z for z in rows(name) if z['tag']==tag and z['mode']==mode]
        trials=group('trials')
        a=group('windows')
        lanes=group('lanes')
        tail=group('tail')
        counts=total(trials,'oob')
        denom=total(tail,'oob_observed')
        assert all(int(v['gap_ms'])<=int(v['last_end_bin']) for v in tail)
        for window,stage in dict.fromkeys((e['window'],e['group']) for e in a):
            part=[e for e in a if e['window']==window and e['group']==stage]
            rep=[v for v in lanes if v['phase']==stage and window=='phase' and int(v['bytes'])>0]
            summary.append(dict(tag=tag,mode=mode,window=window,period=stage,observations=len(part),
                ms=med(part,'ms'),gbps=med(part,'gbps'),active=med(part,'active'),
                oob=total(part,'oob'),oob_share=100*total(part,'oob')/denom if denom else '',
                phy=total(part,'phy'),retrans=total(part,'retrans'),rebytes=total(part,'rebytes'),
                softnet_drop=total(part,'softnet_drop'),alloc_err=total(part,'alloc_err'),
                softirq=total(part,'softirq_jiffies'),rq_mib=med(part,'rq_mib'),rwnd_pct=med(part,'rwnd_pct'),
                rx_queues=med(part,'rx_queues'),peak_queue_pct=med(part,'peak_queue_pct'),
                unshared_median=med([v for v in rep if v['sharing']=='1'],'gbps'),
                shared_median=med([v for v in rep if v['sharing'] and int(v['sharing'])>1],'gbps'),
                ack_median=med(rep,'ack_gbps'),rcv_window=med(rep,'rcv_wnd_mib'),
                oob_observed=denom,oob_total=counts,phy_total=total(trials,'phy'),
                rebytes_total=total(trials,'rebytes'),rebytes_observed=total(tail,'rebytes_observed'),
                end_gap=med(tail,'gap_ms'),remaining_after_bin=med(tail,'remaining_after_bin'),
                inner_ms=med(tail,'inner_ms'),inner_gbps=med(tail,'inner_gbps'),inner_active=med(tail,'inner_active'),
                rx_batch_ms=med(tail,'rx_batch_ms'),max_rx_ms=max(float(t['worst_rx_batch_ms']) for t in tail),
                max_edge_ms=max(max(float(t['rx_edge_error_ms']),float(t['tx_edge_error_ms'])) for t in tail)))
    export(out,dict(pressure=summary))
    for r in summary:
        if r['window']=='phase':
            print(r['mode'],r['period'],*(round(r[k],2) if r[k]!='' else '' for k in ['gbps','oob','oob_share','phy','rq_mib','rwnd_pct','end_gap']))
if __name__=='__main__':
    assert __debug__
    run(Path(sys.argv[1]))
