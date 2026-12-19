"""Count stacks containing both insertion and a lock slow path, without exporting addresses."""
from pathlib import Path
import csv, re, shlex, subprocess, sys
sys.path.insert(0,'docs/experiments/tcp-partition')
from audit_tcp import export, read

def run(raw, out):
    rows=[]
    for row in csv.DictReader((out/'trials.csv').open()):
        if not row['tag'].startswith('perfcycles-'):continue
        p=raw/('rx-'+row['tag'])/row['file']
        command=['sudo','-n','/usr/bin/perf','script','-i',str(p.with_suffix('.data')),'-F','comm,event,ip,sym,dso']
        if row['dst']=='2':
            command=['ssh','-n','-o','BatchMode=yes','r770-2',shlex.join(command)]
        text=subprocess.check_output(command, text=True,errors='replace')
        stacks=[v for v in text.split('\n\n') if v.strip().startswith('cpnetflux') and ' cycles:pp:' in v]
        assert len(stacks)>1000
        add=[s for s in stacks if 'shmem_add_to_page_cache' in s]
        slow=[s for s in add if 'queued_spin_lock_slowpath' in s]
        t=read(p)['result']['report']['file_timings']
        tail=[v for v in t if v['offset']>=19998441472]
        n=sum(v['length'] for v in tail)
        z=sum(v['direct_node0_bytes'] for v in tail)
        assert n>0 and not int(row['rejects'])
        data=dict(tag=row['tag'],mode=row['mode'],rep=row['rep'],stacks=len(stacks),insertion=len(add),
            insert_spin=len(slow),insert_spin_pct=100*len(slow)/len(stacks),all_spin=sum('queued_spin_lock_slowpath' in v for v in stacks),
            populate_spin=sum('madvise' in v for v in slow),collapse_spin=sum('collapse_file' in v for v in slow),
            copy_iter=sum('_copy_to_iter' in v for v in stacks),clear=sum('kernel_init_pages' in v for v in stacks),
            minority_pct=min(z,n-z)*100/n,ordinary_cpu=row['ordinary_cpu'],ordinary_wait=row['ordinary_wait'])
        rows.append(data)
        print(data)
    export(out,dict(insertion=rows))
if __name__=='__main__':
    assert __debug__
    run(Path(sys.argv[1]),Path(sys.argv[2]))
