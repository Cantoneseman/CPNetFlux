"""Measure system-wide uncore events. No affinity or policy changes."""
import subprocess as sp,os,sys,time,json,csv,collections,statistics as st
from pathlib import Path
EV=','.join('uncore_imc/cas_count_'+d+'_sch'+i+'/' for d in ('read','write')for i in '01')+',unc_upi_rxl_flits.all_data'
def command(args,interval=True):
    return ['sudo','-n','perf','stat','-a','--per-socket','-x,','-e',EV]+(['-I','50'] if interval else [])+[
        '--','/usr/bin/setpriv','--reuid='+str(os.getuid()),'--regid='+str(os.getgid()),'--init-groups','--no-new-privs',*args]
def counters(lines,begin=0,end=1e6,interval=True):
    sums=collections.Counter()
    stamps=set()
    for row in csv.reader(lines.splitlines()):
        if not row or row[0].startswith('#'):continue
        if interval:
            if len(row)<8 or not row[1].startswith('S'):continue
            tick=float(row.pop(0))
            if tick<begin+.10 or tick>end-.05:continue
            stamps.add(tick)
        if not row[0].startswith('S'):continue
        socket,count,val,unit,ev,dur,pct=row[:7]
        assert float(pct)>99 and float(val)>=0
        key='upi' if 'flits' in ev else ('read' if 'read' in ev else 'write')
        assert unit==('' if key=='upi' else 'MiB')
        sums[socket+'_'+key]+=float(val)/(1e6 if key=='upi' else 1024)
    assert sums
    if interval:
        assert len(stamps)>4
        dur=(max(stamps)-min(stamps))*len(stamps)/(len(stamps)-1)
        sums={k:v/dur for k,v in sums.items()}
    return dict(sums)
def quiet():
    dev=Path('/sys/class/net/eno17095np0/statistics')
    def total():return sum(int((dev/k).read_text()) for k in ['rx_bytes','tx_bytes'])
    a=total()
    time.sleep(1)
    assert total()-a<65536 and 'receiver.py 33241 33242 33243' not in sp.check_output(['ps','-eo','args='],text=True)
if __name__=='__main__':
    raw=Path(sys.argv[1])
    raw.mkdir(parents=True)
    sp.run(['g++','-O3','-march=native','-std=c++20','-pthread',str(Path(__file__).with_name('bandwidth.cpp')),'-o',raw/'bandwidth'],check=True)
    quiet()
    def run(label,args):
        p=sp.run(command(args),capture_output=True,text=True,check=True,env=dict(PATH='/usr/bin:/bin',LC_ALL='C'))
        (raw/(label+'.imc')).write_text(p.stderr)
        (raw/(label+'.out')).write_text(p.stdout)
        return p
    idle=counters(run('idle',['sleep','2']).stderr)
    (raw/'idle.json').write_text(json.dumps(idle))
    b=run('bandwidth',[str(raw/'bandwidth')])
    rows=[]
    for mode,rep,a,z,rate,node in csv.reader(b.stdout.splitlines()):
        rates=counters(b.stderr,float(a),float(z))
        rows.append(dict(mode=mode,rep=rep,gib_s=rate,threads_end_node0=node,
                         **{k:rates[k]-v for k,v in idle.items()}))
    with (raw/'bandwidth.csv').open('w') as f:
        w=csv.DictWriter(f,fieldnames=list(rows[0]),lineterminator='\n')
        w.writeheader()
        w.writerows(rows)
    for k in ['read','write','copy']:
        print(k,st.median(float(r['gib_s'])for r in rows if r['mode']==k))
