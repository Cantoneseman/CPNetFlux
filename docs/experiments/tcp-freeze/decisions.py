"""Validate decisions against still-unclaimed ranges and score predictions with no future features."""
import csv, statistics as st
from pathlib import Path
import sys
sys.path.insert(0,'docs/experiments/tcp-partition')
from audit_tcp import export,read,M,SIZE

def ratio(a,b):
    return a/b if b else ''

def run(raw,out):
    decisions, forecasts, scores, unavailable=[],[],[],[]
    for row in csv.DictReader((out/'trials.csv').open()):
        tag,mode,rep=row['tag'],row['mode'],int(row['rep'])
        info=dict(tag=tag,mode=mode,rep=rep)
        x=read(raw/('rx-'+tag)/row['file'])
        assert mode.endswith('packedsmarttaper') and x['service']
        assert x['sender_env']=={'CPNETFLUX_EXPERIMENTAL_SERVICE_TRACE':'snapshot','CPNETFLUX_EXPERIMENTAL_TCP_TAIL':'service'}
        assert x['decisions'] and row['dst']=='1'
        ts=x['result']['report']['file_timings']
        times={t['range_id']:t for t in ts}
        assert sorted(times)==list(range(1,33))
        order={j:sorted([t for t in ts if t['channel_index']==j],
                        key=lambda t:t['tmpfs_time'][0]['tick']) for j in range(8)}
        assert sorted(v[0]['range_id'] for v in order.values())==list(range(1,9))
        all_rates={}
        for i,t in times.items():
            w=t['tmpfs_progress'][:2]
            assert len(w)==2 and all(sum(z[k] for k in ('node0','node1','other'))==64*M for z in w)
            # Keep second 64 MiB inside the same lease even on the smallest tail.
            all_rates[i]=64*M*8e-9/(w[1]['elapsed']-w[0]['elapsed'])
        second={j:all_rates[order[j][1]['range_id']] if len(order[j])>1 else 0 for j in order}
        # Some late lanes complete their first lease after all remaining
        # work has gone. Never invent a zero-rate second lease for them.
        assert sum(v>0 for v in second.values())>=4
        for j in order:
            if len(order[j])==1:
                unavailable.append(dict(**info,lane=j,lease=order[j][0]['range_id'],
                    last_tick=order[j][0]['tmpfs_time'][-1]['tick']))
        seen=set()
        queue=list(range(9,33))
        for n,(j,head,pick,known,fast,acks,ack_fast,service,ack,left) in enumerate(x['decisions']):
            assert 8<head<=16 and pick!=32 and 0<=j<8 and pick not in seen
            assert 0<=fast<=known<=8 and 0<=ack_fast<=acks<=8
            assert (service or fast==0) and (ack or ack_fast==0)
            assert 1<=left<=24 and (pick==head or fast>=3)
            assert times[pick]['channel_index']==j
            assert pick==head or times[pick]['length']<times[head]['length']
            assert len(queue)==left and queue[0]==head
            expected=head
            if fast>=3:
                expected=next((z for z in queue[1:-1] if times[z]['length']<times[head]['length']),head)
            assert pick==expected
            index=queue.index(pick)
            queue[index],queue[0]=queue[0],queue[index]
            queue.pop(0)
            seen.add(pick)
            rec=dict(**info,ordinal=n,lane=j,head=head,selected=pick,left=left,
                     known_service=known,known_ack=acks,service_gbps=service*8e-9,ack_gbps=ack*8e-9,
                     faster_service=fast,faster_ack=ack_fast,swapped=int(pick!=head),
                     saved_bytes=times[head]['length']-times[pick]['length'],
                     true_tail=int(pick>16),second=int(order[j][1]['range_id']==pick),
                     chosen_rate=all_rates[pick])
            decisions.append(rec)
            if not rec['second']: continue
            assert not any(v['tag']==tag and v['mode']==mode and v['rep']==rep and v['lane']==j for v in forecasts)
            slow=int(sum(speed>1.15*second[j] for speed in second.values() if speed>0)>=3)
            forecasts.append(dict(**rec,slow=slow,service=int(fast>=3),delivery=int(ack_fast>=3),
                                  corroborate=int(ack_fast>=3 and fast>=3),
                                  missing_only=int((fast>=3) if service else (ack_fast>=3))))
        assert queue[0]>16 and queue[-1]==32
    for tag,mode in sorted(set((x['tag'],x['mode']) for x in decisions)):
        group=[r for r in forecasts if r['tag']==tag and r['mode']==mode]
        claims=[v for v in decisions if v['tag']==tag and v['mode']==mode]
        n=len(set(r['rep'] for r in claims))
        for name in ['service','delivery','corroborate','missing_only']:
            positive=sum(v[name] for v in group)
            truth=sum(v['slow'] for v in group)
            hits=sum(v[name]*v['slow'] for v in group)
            rec=dict(tag=tag,mode=mode,method=name,runs=n,decisions=len(claims),
                     changed=sum(v['swapped'] for v in claims),true_tail=sum(v['true_tail'] for v in claims),
                     evaluated=len(group),unscored=8*n-len(group),
                     no_second=sum(v['tag']==tag and v['mode']==mode for v in unavailable),
                     own_pending=sum(not r['service_gbps'] for r in group),
                     own_no_ack=sum(not r['ack_gbps'] for r in group),all_completed=sum(r['known_service']==8 for r in group),
                     actual=truth,predicted=positive,hits=hits,precision=ratio(hits,positive),
                     recall=ratio(hits,truth),f1=ratio(2*hits,positive+truth),
                     disagreement=sum(r['service']!=r[name] for r in group))
            scores.append(rec)
            print(tag,mode,name,*(rec[k] for k in ['evaluated','own_pending','actual','predicted','hits','disagreement','true_tail']))
    export(out,dict(decisions=decisions,forecasts=forecasts,scores=scores,no_second=unavailable))

if __name__=='__main__':
    assert __debug__
    run(Path(sys.argv[1]),Path(sys.argv[2]))
