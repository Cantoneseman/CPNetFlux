import csv,json,sys,re,collections
from pathlib import Path
from measure import counters
from audit import read,save,audit
j=Path(sys.argv[1])
a=j.parent/'artifacts'
out=[]
for dst in (1,2):
    idle=read(j/f'mem{dst}'/'idle.json')
    def emit(mode,phase,rates,speed,sec,**kw):
        row=dict(dst=dst,mode=mode,phase=phase,gbps=speed,seconds=sec)
        for key in ('S0_read','S0_write','S1_read','S1_write','S0_upi','S1_upi'):
            row[key]=(rates[key]-idle[key]) if key in idle else 0
        row['read_gib_payload']=(row['S0_read']+row['S1_read'])*8*2**30/1e9/speed
        row['write_gib_payload']=(row['S0_write']+row['S1_write'])*8*2**30/1e9/speed
        row['upi_Mflit_gib']=(row['S0_upi']+row['S1_upi'])*8*2**30/1e9/speed
        out.append(row)
        print(dst,mode,phase,*[round(row[k],3)for k in ('gbps','S0_read','S0_write','S1_read','S1_write','read_gib_payload','write_gib_payload','upi_Mflit_gib')])
    for name in ('mm','cold'):
        p=a/'rx-cap-anon'/f'{name}-{dst}.json'
        if not p.exists():continue
        r=read(p)['result']
        log=(j/f'{name}-{dst}.imc').read_text()
        prep,beg,sec=map(float,re.search('CPNETFLUX_PHASE (.*)',log)[1].split())
        assert r['send']['sha256']==r['receive']['sha256']
        if prep>1:emit(name,'prepare',counters(log,0,prep),16*(1<<30)*8e-9/prep,prep)
        emit(name,'data',counters(log,beg,beg+sec),r['receive']['gbps'],sec)
    for root in sys.argv[3:]:
        for f in sorted((a/root).glob(f'double-{3-dst}-?-*.json')):
            r=read(f)
            if 'target' not in r:continue
            assert r['target']['hashes']==read(f.parent/f'double-source-{3-dst}.json')['hashes']
            sec=r['result']['seconds']
            rates={k:v/sec for k,v in counters(r['result']['imc'],interval=False).items()}
            emit(r['alg']+str(r['i']),root,rates,r['gbps'],sec)
if out:save(Path(sys.argv[2])/'traffic.csv',out)
