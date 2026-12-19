"""Classify local layout samples and correct per-socket traffic for idle rate."""
import sys,subprocess as sp,shlex,csv,re
from pathlib import Path
sys.path.insert(0,'docs/experiments/receive-capacity')
from measure import counters
root=Path(sys.argv[1])/'locks'
out=[]
for h in [1,2]:
    def call(*cmd):
        args=list(map(str,cmd))
        if h==2:args=['ssh','-n','r770-2',shlex.join(args)]
        return sp.check_output(args,text=True)
    def imc(name):
        text=call('cat',root/(name+'.stat'))
        sec=max(float(x[5])/int(x[1])*1e-9 for x in csv.reader(text.splitlines()) if x and x[0].startswith('S'))
        return counters(text,interval=False),sec
    idle,dur=imc('idle')
    for layout in ['block','interleave','local','merge']:
        values,wall=imc(layout)
        rates={k:(values.get(k,0)-idle.get(k,0)*wall/dur)/2 for k in ('S0_read','S0_write','S0_upi','S1_read','S1_write','S1_upi')}
        trace=call('sudo','-n','perf','script','-i',root/(layout+'.data'),'-F','comm,event,ip,sym,dso')
        chains=[s for s in trace.split('\n\n') if s.strip().startswith('layout') and 'cycles:pp:' in s]
        assert len(chains)>100
        add=[s for s in chains if 'shmem_add_to_page_cache' in s]
        out.append(dict(host=h,layout=layout,samples=len(chains),insert=len(add),
                        slow=sum('queued_spin_lock_slowpath' in s for s in add),
                        spin=sum('queued_spin_lock_slowpath' in s for s in chains),
                        elapsed=wall,**rates))
        print(h,layout,len(chains),len(add),out[-1]['slow'],*[round(v,3) for v in rates.values()])
with open(sys.argv[2],'w') as f:
    w=csv.DictWriter(f,fieldnames=list(out[0]),lineterminator='\n')
    w.writeheader()
    w.writerows(out)
