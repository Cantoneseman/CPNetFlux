"""Match copy intervals to system-wide per-socket counters. No affinity changes."""
from audit_tcp import *
import json
def report(archive,root,out,tag):
    assert __debug__
    data=root/tag
    stamp=(data/'stamp').read_text()
    v=stamp.splitlines()[0][:9]
    assert (archive/(v+'.id')).read_text().splitlines()[0]==stamp.splitlines()[0]
    if tag=='copy25':assert v=='8cbab2514' and '2fceb7002e1cca679f77624c3370ad3f051056cdc39ad6c72370fc3596b93987' in stamp
    rows=[]
    mem=[]
    for d in (1,2):
        mem.extend(dict(host=d,**r) for r in csv.DictReader((root/f'mem{d}/bandwidth.csv').open()))
        idle=read(root/f'mem{d}/idle.json')
        def rate(sums,seconds,interval=True):
            net={k:(v*(seconds if interval else 1)-seconds*idle[k])*G/SIZE for k,v in sums.items()}
            return dict(**net,**{k:sum(v for j,v in net.items() if j.endswith('_'+k)) for k in ['read','write','upi']})
        for f in sorted(data.glob(f'*-{d}.json')):
            x=read(f)
            u=x['rx']
            tx=x['tx']
            rep,mode,dst=f.stem.split('-')
            for h,z in [(d,u),(3-d,tx)]:
                assert z['sha256']==u['sha256'] and z['transport']=='v3_tcp' and z['checksum']=='crc32c'
                assert z['bytes']==SIZE and z['lanes']==8 and z['local']==f'192.168.100.{h}' and z['peer']==f'192.168.100.{3-h}'
                assert x['before'][h-1][1]==x['after'][h-1][1]
            log=f.with_suffix('.imc').read_text()
            t=u['until_data_s']
            seconds=u['transfer_s']
            stats=rate(counters(log,t,t+seconds),seconds)
            for line in log.splitlines():
                if line.startswith('CPNETFLUX_NUMA '):
                    stats.update(zip(('numa_hint','numa_local','numa_migrated','pgmigrate'),map(int,line.split()[1:])))
            delta=lambda k:x['after'][d-1][0][k]-x['before'][d-1][0][k]
            rows.append(dict(dst=d,mode=mode,rep=rep,gbps=u['gbps'],prep=u['prepare_s'],until_data=t,seconds=seconds,
                total=t+seconds,total_gbps=200/(t+seconds),sha_s=u['sha_s'],payload=u['sha256'],
                total_cpu_gib=(u['prepare_cpu']+u['cpu_s'])*G/SIZE,
                **{k+'_gib':u[k]*G/SIZE for k in ('header_cpu','read_cpu','crc_cpu','state_cpu','cpu_s','prepare_cpu')},
                faults=u['minor_faults'],prep_faults=u['prepare_minor'],oob=delta('rx_out_of_buffer'),
                phy=delta('rx_discards_phy'),rwnd=100*tx['rwnd_limited_us']/max(tx['busy_us'],1),
                rebytes=tx['rebytes'],**stats))
        if tag!='copy25':continue
        for f in sorted((archive/f'rx-imc-budgetb{d}').glob('gb25-?-?-*.json')):
            x=read(f)
            r=x['result']
            rows.append(dict(dst=d,mode=x['alg'],rep=x['i'],seconds=r['seconds'],gbps=x['gbps'],
                             **rate(counters(r['imc'],interval=False),r['seconds'],False)))
    out.mkdir(exist_ok=True,parents=True)
    export(out,dict(copy=rows,bandwidth=mem))
    for v in rows:
        print(v['dst'],v['mode'],*(round(v[k],3) for k in ('gbps','total_gbps','read_cpu_gib','read','write','upi') if k in v))
if __name__=='__main__':
    report(*map(Path,sys.argv[1:4]),sys.argv[4])
