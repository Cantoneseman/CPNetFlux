"""Use the existing explicit-bind V3 anonymous bench, save receiver perf output."""
import os,sys,json,time,shlex
from pathlib import Path
sys.path.insert(0,'tools/test')
import run_cpnetflux_v3_memory_crosshost as m
from measure import command
assert __debug__
out=Path(os.environ['CPNETFLUX_RX_ARTIFACTS'])/'rx-cap-anon'
out.mkdir()
def hosts(cmd):
    result=[m.run_capture(h,cmd) for h in ('local','r770-2')]
    assert all(not p.returncode for p in result)
    return [p.stdout.strip() for p in result]
def snap():
    x=hosts("cd /home/Su/projects/CPNetFlux && git diff --quiet HEAD && git rev-parse HEAD && sha256sum build/{build-info.json,cpnetflux-v3-memory-bench,cpnetflux} && ip route get 192.168.100.$(if ip addr show eno17095np0 | grep -q 192.168.100.1; then echo 2;else echo 1;fi); ethtool -S eno17095np0|grep rx_out_of_buffer; cat /sys/class/net/eno17095np0/statistics/{rx,tx}_bytes; grep -E '^pswpout|^oom_kill' /proc/vmstat")
    assert x[0].splitlines()[:4]==x[1].splitlines()[:4] and x[0].startswith(os.environ['CPNETFLUX_RX_VERSION'])
    return x
normal=m.shell_command
def wrapped(binary,role,*args):
    cmd=normal(binary,role,*args)
    if role!='receive':return cmd
    args=shlex.split(cmd)
    args.insert(2,'CPNETFLUX_BENCH_INTERVALS=1')
    return 'LC_ALL=C '+shlex.join(command(args))+' 2>'+shlex.quote(str(log))
m.shell_command=wrapped
rec=out/'results.jsonl'
rec.touch()
for i,mode in enumerate(('mm','cold')):
    for src,dst in [(1,2),(2,1)]:
        port=50430+i*2+src
        assert hosts(f'ls -d /dev/shm/cpnetflux-v3-cross-{port}-* 2>/dev/null || true')==['','']
        for _ in range(300):
            before=snap()
            time.sleep(1)
            if before==snap() and hosts("ps -eo args=|grep '[r]eceiver.py 33241 33242 33243'; ss -Htn state established |grep 192.168.100. || true")==['','']:break
        else:raise RuntimeError('busy')
        log=out.parent.parent/'capacity'/f'{mode}-{dst}.imc'
        result=m.run_case('/home/Su/projects/CPNetFlux/build/cpnetflux-v3-memory-bench',f'r770-{src}',f'r770-{dst}',mode,8,16<<30,port,rec)
        after=snap()
        if dst==2:log.write_text(m.run_capture('r770-2','cat '+shlex.quote(str(log))).stdout)
        assert 'CPNETFLUX_PHASE' in log.read_text()
        (out/f'{mode}-{dst}.json').write_text(json.dumps(dict(before=before,after=after,result=result)))
        print(dst,mode,result['receive']['gbps'],flush=True)
