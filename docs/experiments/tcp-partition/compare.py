"""Paired summary. Inputs must come from audit_tcp.py, never compare across tags."""
import csv,statistics as st,sys
from pathlib import Path
from audit_tcp import export,SIZE
def compare(directory):
    trials=list(csv.DictReader((directory/'trials.csv').open()))
    pairs=list(csv.DictReader((directory/'pairs.csv').open()))
    records=[]
    for tag in sorted(set(r['tag'] for r in trials if r['tag'].startswith('bare-'))):
        eligible=[v for v in trials if v['tag']==tag]
        for arm in sorted(set(r['mode'] for r in eligible)):
            group=sorted([v for v in eligible if v['mode']==arm],key=lambda x:int(x['rep']))
            ref=next(v['mode'] for v in eligible if v['mode'].startswith('packed'))
            assert len(group)==4
            deltas=sorted([v for v in pairs if v['tag']==tag and v['mode']==arm and v['ref']==ref],key=lambda v:int(v['rep']))
            assert len(deltas)==(0 if ref==arm else 4)
            rate=lambda l,k='gbps':[float(v[k]) for v in l]
            total=lambda k:sum(int(v[k]) for v in group)
            gbps=rate(group)
            delta=rate(deltas)
            cpu=rate(deltas,'cpu_gib')
            row=dict(tag=tag,arm=arm.split('packed')[0] or 'prior',mode=arm,**{'r'+str(i+1):v for i,v in enumerate(gbps)},
                **{'d'+str(i+1):v for i,v in enumerate(delta)},median=st.median(gbps),sd=st.stdev(gbps),
                wins=sum(x>0 for x in delta) if delta else '',paired=st.median(delta) if delta else '',
                cpu_delta=st.median(cpu) if cpu else '',oob=total('oob'),phy=total('phy'),rebytes=total('rebytes'),
                retrans_pct=total('rebytes')*100/(4*SIZE),rejects=total('rejects') if group[0]['rejects'] else '',
                short=sum(v<99 for v in rate(group,'coverage')) if group[0]['coverage'] else '',
                **{k:st.median(rate(group,k)) if group[0][k]!='' else '' for k in ('rwnd_pct','free_2m','coverage','faults','cpu_gib','seconds','sha_s','with_sha_s','with_sha_gbps')})
            records.append(row)
            print(tag[-1],row['arm'],*(round(v,2) for v in gbps),'|',*[round(row[k],4) if row[k]!='' else '-' for k in ('median','sd','wins','paired','cpu_gib','oob','phy','retrans_pct','coverage','rejects','rwnd_pct','sha_s','with_sha_gbps')])
    export(directory,dict(paired_summary=records))
if __name__=='__main__':compare(Path(sys.argv[1]))
