"""End-to-end archive consistency checks. Run after the benchmark."""
import csv
from pathlib import Path
import sys
from statistics import median

def load(root,name):
    with (root/(name+'.csv')).open() as f:
        return list(csv.DictReader(f))


def validate(out):
    assert __debug__
    trials=load(out,'trials')
    table=load(out,'groups')
    pairs=load(out,'pairs')
    links=load(out,'network')
    assert len(links)==len(trials)*2
    assert len(set(x['config_file_sha256'] for x in links))==1
    assert len(set((x['campaign'],x['file']) for x in trials))==len(trials)
    assert len(set(x['sha256'] for x in trials))==len(trials)
    assert len(set(x['payload'] for x in trials))==1
    assert len(load(out,'builds'))==1
    chapters=sorted(set(x['campaign'] for x in trials))
    for tag in chapters:
        rs=[r for r in trials if r['campaign']==tag]
        assert len(set(x['position'] for x in rs))==len(set(x['mode'] for x in rs))
        if tag.startswith('bare-'):
            assert all(not x['coverage'] and not x['tail_ms'] and not x['saves'] for x in rs)
            assert len([x for x in pairs if x['campaign']==tag])==len(rs)-4
            assert all(not x['tail_ms_diff'] and not x['saves_diff'] for x in pairs if x['campaign']==tag)
            if len(rs)==16:
                transitions=[]
                for i in '0123':
                    order=sorted((r for r in rs if r['rep']==i),key=lambda r:int(r['position']))
                    transitions.extend((a['mode'],b['mode']) for a,b in zip(order,order[1:]))
                assert len(set(transitions))==12
        for r in rs:
            assert int(r['rx'])>=16<<30 and int(r['tx'])>=16<<30
            assert abs(float(r['seconds'])+float(r['sha_s'])-float(r['with_sha_s']))<1.e-6
            assert abs(float(r['with_sha_gbps'])-((16<<30)*8e-9/float(r['with_sha_s'])))<1.e-6
            network=[x for x in links if (x['campaign'],x['mode'],x['rep'])==(tag,r['mode'],r['rep'])]
            assert len(network)==2
            for x in network:
                if x['role']=='rx':
                    assert x['rx_bytes']==r['rx'] and x['rx_out_of_buffer']==r['oob'] and x['rx_discards_phy']==r['phy']
                else:
                    assert x['tx_bytes']==r['tx']
            assert all(int(x[k])==0 for x in network for k in
                       ('rx_crc_errors_phy','tx_errors_phy','tx_discards_phy','oom_kill','pswpin','swapout'))
        for g in (x for x in table if x['campaign']==tag):
            xs=[x for x in rs if x['mode']==g['mode']]
            assert len(xs)==int(g['n'])
            for k in ('gbps','seconds','cpu_gib','with_sha_s','sha_s','faults','rwnd_pct'):
                assert abs(float(g[k])-median(float(x[k]) for x in xs))<1.e-6
            for k in ('oob','phy','retrans','rebytes'):
                assert int(g[k+'_sum'])==sum(int(x[k]) for x in xs)
    flows=load(out,'flows')
    assert len(flows)==8*len(trials)
    assert all(not r['feedback_frames'] for r in flows if r['campaign'].startswith('bare-'))
    diag=[x for x in trials if x['campaign'].startswith('diag-')]
    lanes=load(out,'timeline/lanes')
    assert len(lanes)==8*len(diag)
    for x in lanes:
        z=[f for f in flows if (f['campaign'],f['mode'],f['rep'],f['channel'])==
           (x['campaign'],x['mode'],x['rep'],x['lane'])]
        assert len(z)==1 and z[0]['napi']==x['napi'] and z[0]['rebytes']==x['rebytes']
    print('Audited',len(trials),'files,',len(flows),'data connections,',len(links),'endpoint deltas.')
    print('Totals',[(k,sum(int(x[k]) for x in trials)) for k in ('major','softnet','oob','phy','retrans','rebytes')])

if __name__=='__main__':
    validate(Path(sys.argv[1]))
