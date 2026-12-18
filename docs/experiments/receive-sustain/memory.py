import sys,json,time,subprocess as sp,pathlib,os
sys.path.insert(0,'tools/test')
import run_cpnetflux_v3_memory_crosshost as m
assert __debug__
base=pathlib.Path(os.environ['CPNETFLUX_RX_ARTIFACTS'])
run=base/'rx-sustain-memory'
run.mkdir()
def hosts(cmd):
    return [m.run_capture(h,cmd).stdout.strip() for h in ('local','r770-2')]
def snap():
    data=hosts("cd /home/Su/projects/CPNetFlux && git diff --quiet HEAD && git rev-parse HEAD && sha256sum build/{build-info.json,cpnetflux-v3-memory-bench} && ip route get 192.168.100.$(if ip addr show eno17095np0 | grep -q 192.168.100.1; then echo 2;else echo 1;fi); ethtool -S eno17095np0|grep rx_out_of_buffer; cat /sys/class/net/eno17095np0/statistics/{rx,tx}_bytes; grep -E '^pswpout|^oom_kill' /proc/vmstat")
    assert data[0].splitlines()[:3]==data[1].splitlines()[:3] and data[0].startswith(os.environ['CPNETFLUX_RX_VERSION'])
    return data
def idle():
    assert hosts("ps -eo args=|grep '[r]eceiver.py 33241 33242 33243'; ss -Htn state established |grep 192.168.100. || true")==['','']
    r=snap();time.sleep(1)
    assert r==snap()
    return r
record=run/'results.jsonl'
record.touch()
for i,mode in enumerate(['mm','cold','mf']):
    for src,dst in [(1,2),(2,1)]:
        port=50390+i*2+src
        assert hosts(f'ls -d /dev/shm/cpnetflux-v3-cross-{port}-* 2>/dev/null || true')==['','']
        before=idle()
        result=m.run_case('/home/Su/projects/CPNetFlux/build/cpnetflux-v3-memory-bench',f'r770-{src}',f'r770-{dst}',mode,8,16<<30,port,record)
        after=snap()
        (run/f'{mode}-{src}.json').write_text(json.dumps(dict(before=before,after=after,result=result)))
        print(src,mode,result['receive']['gbps'],result['receive']['prepare_s'],result['receive']['cpu_s'],result['send']['retrans'],flush=True)
