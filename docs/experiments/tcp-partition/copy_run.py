"""CPNetFlux explicit-bind V3 isolated copy experiment. Execute on R1."""
from pathlib import Path
import time,sys,subprocess as sp,shlex,json,os,re,runpy,csv
sys.path[:0]=['tools/test','docs/experiments/receive-capacity']
import run_cpnetflux_v3_memory_crosshost as m
from measure import command,counters
assert __debug__
RAW=Path(sys.argv[1])
tag=sys.argv[2]
size=25_000_000_000
assert re.fullmatch('[a-z0-9-]+',tag)
out=RAW/tag
out.mkdir()
binary='/home/Su/projects/CPNetFlux/build/cpnetflux-v3-memory-bench'
ip=lambda h:f'192.168.100.{h}'
def shell(host,cmd):
    exec_cmd='cd /home/Su/projects/CPNetFlux && '+cmd
    return ['bash','-c',exec_cmd] if host==1 else ['ssh','-n','-o','BatchMode=yes','r770-2',exec_cmd]
def both(cmd):
    return [sp.check_output(shell(h,cmd),text=True).strip() for h in (1,2)]
code="""
import json,runpy,os
p=runpy.run_path('docs/experiments/receive-sustain/run.py')
assert not p['bacs_active']()
p['stats'].__globals__['root']='/dev/shm'
s=p['stats']()
assert s['free']>26_000_000_000 and s['avail']>31_000_000_000
print(json.dumps([s,p['snapshot']()]))
"""
def snap():
    return [json.loads(x) for x in both(shlex.join(['python3','-B','-c',code]))]
def verify():
    stamp=both('git diff --quiet HEAD && git rev-parse HEAD && sha256sum build/{cpnetflux-v3-memory-bench,cpnetflux,cpnetflux-gridftp-server,cpnetflux-tree-download-client,build-info.json} && grep -E "^(CMAKE_(CXX|GENERATOR|BUILD_TYPE)|CPNETFLUX_)" build/CMakeCache.txt|LC_ALL=C sort|sha256sum')
    assert stamp[0]==stamp[1] and stamp[0].startswith(os.environ['CPNETFLUX_RX_VERSION'])
    return stamp[0]
identity=verify()
(out/'stamp').write_text(identity)
def idle():
    a=snap()
    time.sleep(5)
    b=snap()
    for x,y in zip(a,b):
        assert x[1]==y[1] and sum(y[0][k]-x[0][k] for k in ('rx_bytes','tx_bytes'))<65536
    return b
def launch(host,args):
    return sp.Popen(shell(host,shlex.join(['python3','-B','-c',"""
import sys,tempfile,subprocess
with tempfile.TemporaryDirectory(prefix='cpnetflux-traffic-',dir='/dev/shm') as d:
    sys.exit(subprocess.run(sys.argv[1:]+[d],timeout=160).returncode)
""",*args])),stdin=sp.DEVNULL,stdout=sp.PIPE,stderr=sp.PIPE,text=True)
for rep,mode in enumerate(sys.argv[3:]):
    assert mode in ('mm','map','fresh','cold','stripemap','stripefolio')
    for dst in ((2,) if os.environ.get('CPNETFLUX_RX_DIRECTION')=='forward' else (2,1)):
        src=3-dst
        port=51080+rep*2+dst
        label=f'{rep}-{mode}-{dst}'
        assert verify()==identity
        before=idle()
        trace=['CPNETFLUX_RECEIVER_PLACEMENT_PROFILE=1'] if tag.startswith('grid') else []
        roles=lambda h,r:['/usr/bin/env','-i','PATH=/usr/bin:/bin','CPNETFLUX_BENCH_INTERVALS=1',*trace,binary,r,ip(h),ip(3-h),str(port),'8',str(size),mode]
        tx=launch(src,roles(src,'send'))
        try:
            m.wait_ready(tx)
            rx=launch(dst,command(roles(dst,'receive')))
            try:
                a,log=rx.communicate(timeout=155)
                (out/(label+'.imc')).write_text(log)
                assert rx.returncode==0,(rx.returncode,log[-400:])
            finally:
                if rx.poll() is None:m.stop(rx)
            b,err=tx.communicate(timeout=90)
            assert tx.returncode==0,err[-350:]
        finally:
            if tx.poll() is None:m.stop(tx)
        after=snap()
        sender,receiver=json.loads(b),json.loads(a)
        assert receiver['sha256']==sender['sha256']
        for h,x in enumerate(after,1):
            assert x[1]==before[h-1][1]
            assert x[0]['oom_kill']==before[h-1][0]['oom_kill']
            assert x[0]['rx_bytes' if h==dst else 'tx_bytes']-before[h-1][0]['rx_bytes' if h==dst else 'tx_bytes']>=size
        for h,z in [(src,sender),(dst,receiver)]:
            assert z['local']==ip(h) and z['peer']==ip(3-h) and z['bytes']==size
            assert z['transport']=='v3_tcp' and z['checksum']=='crc32c' and z['lanes']==8
        row=dict(dst=dst,before=before,after=after,rx=receiver,tx=sender,rep=rep)
        (out/(label+'.json')).write_text(json.dumps(row))
        print(label,round(receiver['gbps'],2),round(receiver['read_cpu']*(1<<30)/size,4),round(receiver['prepare_s'],2),flush=True)
