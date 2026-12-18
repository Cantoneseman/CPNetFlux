from pathlib import Path
import csv,sys,statistics as st,json
from audit import read,save
base=Path(sys.argv[1]);out=Path(sys.argv[2])
mem=[];anon=[]
for h in (1,2):
    root=base/f'mem{h}'
    for d in csv.DictReader((root/'bandwidth.csv').open()):
        row=dict(dst=h,**d)
        for k in ('S1_read','S1_write','S1_upi'):row.setdefault(k,'')
        mem.append(row)
    for mode in ('mm','cold'):
        d=read(base.parent/'artifacts/rx-cap-anon'/f'{mode}-{h}.json')
        identities={tuple(item.splitlines()[:4]) for step in ('before','after') for item in d[step]}
        assert len(identities)==1
        revision,info,bench,client=identities.pop()
        assert revision.startswith('9ced38807')
        rec=d['result']['receive']
        sent=d['result']['send']
        assert sent['sha256']==rec['sha256'] and rec['bytes']==16<<30 and rec['lanes']==8
        assert rec['local']=='192.168.100.'+str(h) and rec['peer']=='192.168.100.'+str(3-h)
        assert rec['checksum']=='crc32c' and rec['transport']=='v3_tcp'
        def snap(k):
            v=d[k][h-1].splitlines()
            return [int(v[-5].split(':')[-1]),int(v[-4]),int(v[-3]),int(v[-2].split()[-1]),int(v[-1].split()[-1])]
        oob,rx,tx,swap,oom=[x-y for x,y in zip(snap('after'),snap('before'))]
        assert not swap and not oom and rx>=16<<30
        anon.append(dict(dst=h,build=revision,bench=bench.split()[0],**{k:v for k,v in rec.items() if k not in ('connections','busy_us','rwnd_limited_us','retrans')},
            data_plus_prepare_gbps=16*(1<<30)*8e-9/(rec['transfer_s']+rec['prepare_s']),
            oob=oob,rx=rx,tx=tx,retrans=sent['retrans'],rwnd=100*sent['rwnd_limited_us']/sent['busy_us']))
save(out/'bandwidth.csv',mem)
save(out/'anonymous.csv',anon)
