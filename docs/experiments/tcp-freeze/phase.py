"""Compare completion phases while retaining mixed and last-observation buckets."""
import sys, csv, statistics as st
from collections import defaultdict, Counter
from pathlib import Path
sys.path.insert(0,'docs/experiments/tcp-partition')
from audit_tcp import export,read,join,lane_phases,M,SIZE
CUT=SIZE*4//5//(2*M)*(2*M)

def run(raw,out):
    summary,lanes,delta,overlap=[],[],[],[]
    for row in csv.DictReader((out/'trials.csv').open()):
        if not row['tag'].startswith('diag-'):continue
        tag,mode,rep=row['tag'],row['mode'],int(row['rep'])
        info=dict(tag=tag,mode=mode,rep=rep,dst=row['dst'])
        root=raw/('rx-'+tag)
        x=read(root/row['file'])
        trace=join(root,row)
        ts=x['result']['report']['file_timings']
        end=[max(e['tick_ms'] for e in trace if e[f'lane{i}']) for i in range(8)]
        first=min(end)
        tail=[e for e in trace if e['tick_ms']>first and e['tick_ms']<max(end)]
        residual=sum(e['gbps']*50e6/8 for e in trace if e['tick_ms']>first)
        ordinary=Counter()
        node0,node1=Counter(),Counter()
        controlled='sync' in mode
        for t in ts:
            pos=t['offset']
            for w in t['tmpfs_time']:
                b=w['node0']+w['node1']+w['other']
                if controlled:
                    ordinary[w['tick']]+=min(b,max(0,pos+b-CUT))
                node0[w['tick']]+=w['node0']
                node1[w['tick']]+=w['node1']
                pos+=b
            assert pos==t['offset']+t['length']
        assert not controlled or sum(ordinary.values())==SIZE-CUT
        assert sum(1 for t in ts if t['mapped_write']['page_preparation']['failures'])==0 or not controlled
        for e in trace:
            n=e['tick_ms']//50
            e['active']=sum(e[f'lane{i}']>0 for i in range(8))
            e['ordinary']=ordinary[n]
            e['n0']=node0[n]
            e['n1']=node1[n]
            if n==0:e['stage']='start'
            elif e['tick_ms']>=first:e['stage']='finish'
            elif controlled and ordinary[n]>0:e['stage']='ordinary' if ordinary[n]==node0[n]+node1[n] else 'mixed'
            else:e['stage']='bulk'
        def med(z,k):
            return st.median(a[k] for a in z) if z else ''
        def avg(z,k):
            return st.mean(a[k] for a in z) if z else ''
        def total(z,k):
            return sum(a[k] for a in z)
        def count(z,k):
            return sum(a[k]>0 for a in z)
        after_first_ms=max(end)-first
        bulk_rate=avg([e for e in trace if 0<e['tick_ms']<first],'gbps')
        delta.append(dict(**info,first_end_bin=first,last_end_bin=max(end),gap_ms=after_first_ms,
             remaining_after_bin=round(residual),inner_ms=len(tail)*50,inner_gbps=avg(tail,'gbps'),inner_active=avg(tail,'active'),
             first_ordinary_ms=min((e['tick_ms'] for e in trace if e['ordinary']),default=''),
             first_reject_ms=trace[0]['first_reject_ms'],oob_observed=total(trace,'oob'),oob_total=row['oob'],
             phy_observed=total(trace,'phy'),phy_total=row['phy'],rebytes_observed=total(trace,'rebytes'),rebytes_total=row['rebytes'],
             oob_ticks=count(trace,'oob'),retrans_ticks=count(trace,'rebytes'),rx_batch_ms=med(trace,'rx_collect_ms'),
             worst_rx_batch_ms=max(a['rx_collect_ms'] for a in trace),sync_rtt_ms=trace[0]['sync_rtt_ms'],
             rx_edge_error_ms=max(abs(a['end_rx_ms']-a['tick_ms']-50) for a in trace),
             tx_edge_error_ms=max(abs(a['end_tx_ms']-a['tick_ms']-50) for a in trace),
             bulk_gbps=bulk_rate))
        # Fixed, contiguous windows are used for per-socket counters. A
        # classification (e.g. 'mixed') can recur and is not contiguous.
        for e in trace:
            e['phase']='finish' if e['tick_ms']>=first else 'first_s' if e['tick_ms']<1000 else 'second_s' if e['tick_ms']<2000 else 'later'
        for item in lane_phases(row,x,trace):
            item.update(rep=rep,ack_gbps=item['acked']*8e-6/item['ms'])
            lanes.append(item)
        assert sum(a['bytes'] for a in lanes if (a['tag'],a['rep'],a['mode'])==(tag,rep,mode))==SIZE
        for key in ['phase','stage','speed']:
            if key=='speed':
                for e in trace:e['speed']='90+' if e['gbps']>=90 else 'below90'
            for phase in dict.fromkeys(e[key] for e in trace):
                z=[a for a in trace if a[key]==phase]
                gbps=avg(z,'gbps')
                summary.append(dict(**info,window=key,group=phase,ms=50*len(z),gbps=gbps,active=avg(z,'active'),
                     rq_mib=med(z,'rq_mib'),small_rwnd=med(z,'small_rwnd'),rwnd_pct=100*total(z,'limited_us')/max(1,total(z,'busy_us')),
                     rx_queues=med(z,'active_rx_queues'),peak_queue_pct=med(z,'max_rx_queue_pct'),
                     **{k:total(z,k) for k in ('oob','phy','alloc_err','softnet_drop','squeeze','softirq_jiffies','net_rx',
                         'retrans','rebytes','span_lane_s','read_lane_s','crc_lane_s','worker_minor','collapse_mib','ordinary','n0','n1')}))
        for lag in range(-4,5):
            valid=[(e,trace[i+lag]) for i,e in enumerate(trace) if e['oob'] and 0<=i+lag<len(trace)]
            if valid:
                s=sum(a['oob'] for a,b in valid)
                overlap.append(dict(**info,relative_ms=50*lag,buckets=len(valid),oob=s,
                      **{k:sum(a['oob']*b[k] for a,b in valid)/s for k in ('gbps','rq_mib','rebytes','active','collapse_mib')}))
    export(out,dict(lanes=lanes,windows=summary,tail=delta,lag=overlap))
    for row in delta:
        print(row['tag'],row['mode'],row['rep'],row['gap_ms'],row['oob_observed'],row['oob_total'])

if __name__=='__main__':
    assert __debug__
    run(Path(sys.argv[1]),Path(sys.argv[2]))
