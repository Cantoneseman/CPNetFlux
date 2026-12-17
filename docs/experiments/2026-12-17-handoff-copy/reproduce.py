"""Serial CPNetFlux V3 TCP receive handoff trials from R770-1 project root."""
import os, sys, subprocess as sp, json, hashlib, time, re, resource, shutil, shlex
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path as P
os.umask(0o077)
sys.path.insert(0, str(P.cwd()/'tools/perf'))
import r770_annual_optimized_runner as annual
from r770_tcp_diag import SocketDiagObserver
node=annual.node
H=node.HOST
base=P(os.environ.get('CPNETFLUX_RX_ARTIFACTS','/home/Su/experiments/CPNetFlux/2026-12-17-handoff-copy'))
opt=os.environ.get('CPNETFLUX_RX_VERSION', 'b7049716a')
assert re.fullmatch('[a-f0-9]{9}', opt)
M=1<<20
G=1024*M
sizes={'tiny':[4096]*1024,'smoke':[16*M+91],'small':[65536]*256,'mid':[64*M]*16,'one':[G],
       'double':[16*G],'wide':[2*G]*8,'large':[8*G],'multi':[G]*8,'mix':[512*M]+[4*M]*126+[65536]*128}
env={'PATH':'/usr/sbin:/usr/bin:/bin','HOME':os.environ['HOME'],'LC_ALL':'C'}
ip=lambda h:f'192.168.100.{h}'
def output(*args):
    return sp.check_output(args,env=env,text=True).strip()
def init(tag):
    global root,out,obs,servers
    assert re.fullmatch('[a-z0-9-]+',tag)
    out=base/tag
    out.mkdir()
    root=P('/dev/shm')/('cpnetflux-'+tag)
    root.mkdir()
    obs=None
    servers={}
    node.ROOT=root
    node.OUT=annual.OUT=out
def snapshot():
    dev='eno17095np0'
    checks=['ip route get '+ip(3-H)+' from '+ip(H),'ip -o link show '+dev,'ethtool -i '+dev,
        'ethtool -g '+dev,'ethtool -l '+dev,'ethtool -k '+dev,'ethtool -c '+dev,
        'ethtool -x '+dev+' | grep -E "^[[:space:]]*[0-9]+:"','tc qdisc show dev '+dev,
        'sysctl net.ipv4.tcp_congestion_control net.ipv4.tcp_rmem net.ipv4.tcp_wmem net.core.rmem_max net.core.wmem_max',
        'findmnt -n -o FSTYPE,OPTIONS /dev/shm']
    result={c:output('bash','-eo','pipefail','-c',c) for c in checks}
    assert dev in result[checks[0]] and result[checks[-1]].startswith('tmpfs')
    result['numa_online']=P('/sys/devices/system/node/online').read_text().strip()
    result['memory_allowed']=re.search(r'Mems_allowed_list:\s*(.+)',P('/proc/self/status').read_text())[1]
    return result
def ident(v):
    with (base/(v+'.id')).open() as f:
        stamp=f.read()
    b=base/v
    assert json.loads((b/'share/cpnetflux/build-info.json').read_text())['source_revision']==stamp.splitlines()[0]
    for item in stamp.splitlines()[-4:]:
        sha,path=item.split()
        assert hashlib.file_digest((b/path).open('rb'),'sha256').hexdigest()==sha
    assert output('git','rev-parse','HEAD')==stamp.splitlines()[0]
    sp.run(['git','diff','--quiet','HEAD'],check=True)
    return stamp
def service(v,port):
    b=base/v/'bin'
    argv=[b/'cpnetflux-gridftp-server','--root',root/'src','--host',ip(H),'--port',str(port),
          '--data-port-base',str(59000+(port-46500)*16),'--access-policy','read-only']
    with (out/(v+'.log')).open('xb') as log:
        proc=sp.Popen(argv,env=env,stdin=sp.DEVNULL,stdout=log,stderr=log)
    servers[v]=proc
    for i in range(80):
        if proc.poll()!=None:break
        if ip(H)+':'+str(port) in output('ss','-Hltn','sport','=',str(port)):return proc.pid
        time.sleep(.05)
    raise RuntimeError('CP listener')
def stats():
    net=P('/sys/class/net/eno17095np0/statistics')
    s={p.name:int(p.read_text()) for p in net.iterdir()}
    eth=output('ethtool','-S','eno17095np0')
    for name in ('rx_out_of_buffer','rx_discards_phy','tx_discards_phy','rx_crc_errors_phy','tx_errors_phy'):
        m=re.search(r'\b'+name+r':\s*(\d+)',eth)
        if m:s[name]=int(m[1])
    assert 'rx_out_of_buffer' in s
    cpu=list(map(int,P('/proc/stat').read_text().splitlines()[0].split()[1:9]))
    s['cpu']=sum(cpu[:3]+cpu[5:8])/os.sysconf('SC_CLK_TCK')
    s['softirq']=cpu[6]/os.sysconf('SC_CLK_TCK')
    s['avail']=int(re.search(r'MemAvailable:\s*(\d+)',P('/proc/meminfo').read_text())[1])*1024
    s['free']=shutil.disk_usage(root).free
    s['swapout']=int(re.search(r'pswpout (\d+)',P('/proc/vmstat').read_text())[1])
    s['ns']=time.monotonic_ns()
    return s
def dataset(k):
    st=stats()
    assert st['free']>sum(sizes[k])+G and st['avail']>sum(sizes[k])+5*G
    src=root/'src'/k
    src.mkdir(parents=True)
    def write(it):
        i,n=it
        with (src/f'f{i:05d}').open('xb') as f:
            if n<=4*M:
                f.write(hashlib.shake_256(str(i).encode()).digest(n))
                return
            p=sp.Popen(['head','-c',str(n),'/dev/zero'],stdout=sp.PIPE)
            sp.run(['openssl','enc','-aes-128-ctr','-K','0'*32,'-iv',f'{i<<36:032x}'],
                stdin=p.stdout,stdout=f,check=True)
            assert p.wait()==0
    with ThreadPoolExecutor(4) as pool:list(pool.map(write,enumerate(sizes[k])))
    return audit(src,k,False)
def audit(folder,k,cp):
    t=time.monotonic()
    expected={f'f{i:05d}':n for i,n in enumerate(sizes[k])}
    others=[]
    for entry in folder.iterdir():
        if entry.name not in expected:
            assert cp and ('manifest' in entry.name or 'cpnetflux' in entry.name),entry
            others.append(entry.name)
    def digest(pair):
        name,n=pair
        f=folder/name
        assert not f.is_symlink() and f.is_file() and f.stat().st_size==n
        with f.open('rb') as stream:
            return name+':'+hashlib.file_digest(stream,'sha256').hexdigest()
    with ThreadPoolExecutor(6) as pool:hashes=list(pool.map(digest,expected.items()))
    return {'sha':hashlib.sha256(('\n'.join(hashes)+'\n').encode()).hexdigest(),
        'hashes':hashes,'seconds':time.monotonic()-t,'sidecars':len(others)}
def prep(k,label,src):
    if H!=src:(root/label).mkdir()
    s=stats()
    need=0 if H==src else sum(sizes[k])
    assert s['avail']>need+4*G and s['free']>need+G
    global obs
    assert obs is None
    obs=SocketDiagObserver()
    obs.drain_destroy_events()
    s['softnet']=sum(int(row.split()[1],16) for row in P('/proc/net/softnet_stat').read_text().splitlines())
    return s
def finish():
    global obs
    after=stats()
    after['softnet']=sum(int(row.split()[1],16) for row in P('/proc/net/softnet_stat').read_text().splitlines())
    ev=[x for x in obs.drain_destroy_events() if x['local_ip']==ip(H) and x['peer_ip']==ip(3-H)]
    obs.close()
    obs=None
    return after,ev
def run(k,label,src,alg,v,port):
    target=3-src
    opts=env.copy()
    rep=out/(label+'.json')
    argv=[str(base/v/'bin/cpnetflux'),'download','--host',ip(src),'--port',str(port),
          '--local-bind-address',ip(target),'--source-dir',k,'--dest-dir',str(root/label),
          '--json-summary',str(rep)]
    if not out.name.startswith('rx-stock'):
        argv+=['--phase-timing','on']
        opts["CPNETFLUX_TMPFS_WINDOWS"]="1"
    if alg == "hcopy":
        opts["CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE"]="handoff_copy"
    elif alg == "prep":
        opts["CPNETFLUX_TMPFS_PREPARE"]="handoff_adaptive"
    elif alg in ("worker","pool","handoff","off"):
        opts["CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE"]=alg
    elif alg.startswith("handoff"):
        opts["CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE"]="handoff"
        opts["CPNETFLUX_EXPERIMENTAL_HANDOFF_INTERVAL_MIB"]=alg.removeprefix("handoff")
    profile=out.name.startswith('rx-perf')
    command=argv
    if profile:
        command=['sudo','-n','/usr/bin/perf','record','-q','--no-buildid-cache','-F','799',
             '-e','cycles:pp' if out.name.startswith('rx-perfcycles') else 'cpu-clock','-g','-o',str(out/(label+'.data')),'--',
             '/usr/bin/setpriv','--reuid='+str(os.getuid()),'--regid='+str(os.getgid()),
             '--init-groups','--no-new-privs','/usr/bin/env','-i',
             *(key+'='+value for key,value in opts.items()),*argv]
    before=resource.getrusage(resource.RUSAGE_CHILDREN)
    start=time.monotonic()
    p=sp.run(command,env=opts,capture_output=True,text=True,errors='replace',timeout=120)
    seconds=time.monotonic()-start
    after=resource.getrusage(resource.RUSAGE_CHILDREN)
    res={'profile':profile,'mode_env':{k:v for k,v in opts.items() if k.startswith('CPNETFLUX_')},'seconds':seconds,'rc':p.returncode,'argv':argv,'client':{k:getattr(after,k)-getattr(before,k)
         for k in ['ru_utime','ru_stime','ru_minflt','ru_majflt','ru_nvcsw','ru_nivcsw']}}
    if p.returncode:res['failure']=p.stderr[-900:]
    else:res['report']=json.loads(rep.read_text())
    return res
def check(k,label,cp):
    return audit(root/label,k,cp)
def drop(name):
    assert re.fullmatch('[a-z0-9-]+',name)
    shutil.rmtree(root/name)
def cleanup():
    for proc in servers.values():
        if proc.poll()==None:
            proc.terminate()
            try:proc.wait(4)
            except sp.TimeoutExpired:proc.kill();proc.wait()
    if obs is not None:obs.close()
    if root.is_dir() and not root.is_symlink():shutil.rmtree(root)
    return dict(tmpfs=not root.exists())

def makedirs():
    (root/'src').mkdir()
def node_worker():
    api={f.__name__:f for f in [init,makedirs,snapshot,stats,ident,service,dataset,prep,finish,run,check,drop,cleanup]}
    src=sys.stdin
    try:
        for line in src:
            name,args=json.loads(line)
            try:print(json.dumps([True,api[name](*args)]),flush=True)
            except Exception:
                import traceback
                traceback.print_exc()
                print(json.dumps([False,name]),flush=True)
            if name=='cleanup':break
    finally:
        if 'servers' in globals() and root.exists():cleanup()
def control():
    assert H==1 and __debug__
    tag='rx-'+sys.argv[1]
    groups=sys.argv[2:]
    if not groups or not re.fullmatch('[a-z0-9-]+',tag):
        raise ValueError('use a new run name and one or more data groups')
    if (base/tag).exists() or (P('/dev/shm')/('cpnetflux-'+tag)).exists():
        raise FileExistsError(tag)
    versions=[opt]
    ports={v:46500+i for i,v in enumerate(versions)}
    script=P(__file__).read_bytes()
    assert re.fullmatch('[a-f0-9]{9}',opt)
    assert base.is_absolute()
    bootstrap='import sys;exec(compile(sys.stdin.buffer.read('+str(len(script))+'),"controller","exec"))'
    ssh=sp.Popen(['ssh','-o','BatchMode=yes','r770-2','cd /home/Su/projects/CPNetFlux && CPNETFLUX_RX_ARTIFACTS='+shlex.quote(str(base))+' CPNETFLUX_RX_VERSION='+opt+' python3 -Bu -c '+shlex.quote(bootstrap)],stdin=sp.PIPE,stdout=sp.PIPE)
    ssh.stdin.write(script)
    def call(h,fn,*args):
        if h==1:return fn(*args)
        ssh.stdin.write((json.dumps([fn.__name__,args])+'\n').encode())
        ssh.stdin.flush()
        ok,result=json.loads(ssh.stdout.readline())
        if not ok:raise RuntimeError(result)
        return result
    def both(fn,*args):return {h:call(h,fn,*args) for h in (1,2)}
    def save(name,val):
        (out/(name+'.json')).write_text(json.dumps(val,indent=1))
        return val
    for _ in range(1200):
        if ip(2) not in output('ss','-Htn','state','established'):
            device=P('/sys/class/net/eno17095np0/statistics')
            def traffic():return sum(int((device/key).read_text()) for key in ('tx_bytes','rx_bytes'))
            start=traffic()
            time.sleep(3)
            if traffic()-start<65536:break
        time.sleep(1)
    else:raise RuntimeError('shared link still busy')
    init(tag)
    try:
        call(2,init,tag)
        save('groups',groups)
        both(makedirs)
        initial=save('start',both(snapshot))
        pre=save('space',both(stats))
        for x in pre.values():assert x['free']>10*G and x['avail']>16*G
        flags=None
        for v in versions:
            rows=save(v,both(ident,v))
            assert rows[1]==rows[2] and rows[1].startswith(v)
            current=rows[1].splitlines()[1:-4]
            assert flags is None or flags==current
            flags=current
        for v in versions:
            print(v,both(service,v,ports[v]))
        count=0
        for attempt in range(240):
            a0=stats()
            time.sleep(1)
            a1=stats()
            if sum(a1[i]-a0[i] for i in ('tx_bytes','rx_bytes'))<65536 and ip(2) not in output('ss','-Htn','state','established'):break
        else:raise RuntimeError('link in use')
        for group in groups:
            k,repeats,series=group.split(':')
            algorithms=series.split(',')
            assert k in ("one","large","multi","double","wide") and len(set(algorithms))==len(algorithms)
            assert all(re.fullmatch(r'cp|worker|pool|handoff|hcopy|handoff(?:4|16|64)|auto|prep|off',a) for a in algorithms)
            for src in ((1,) if tag.endswith('-nodes') else (2,) if tag.endswith('-reverse') else (1,2)):
                dst=3-src
                source=save(k+'-source-'+str(src),call(src,dataset,k))
                total=sum(sizes[k])
                for rep in range(int(repeats)):
                    shift=(rep+src-1)%len(algorithms)
                    order=algorithms[shift:]+algorithms[:shift]
                    for alg in order[::1 if (rep//len(algorithms)+src)%2 else -1]:
                        count+=1
                        v=opt
                        label=f'{k}-{src}-{rep}-{alg}'
                        print(label,end=' ',flush=True)
                        for attempt in range(1200):
                            if ip(2) not in output('ss','-Htn','state','established'):
                                a0=stats()
                                time.sleep(.6)
                                a1=stats()
                                if sum(a1[i]-a0[i] for i in ('tx_bytes','rx_bytes'))<65536:break
                            time.sleep(1)
                        else:raise RuntimeError('shared link busy')
                        a=both(prep,k,label,src)
                        res=call(dst,run,k,label,src,alg,v,ports[v])
                        time.sleep(.085)
                        b=both(finish)
                        row={'label':label,'src':src,'k':k,'i':rep,'alg':alg,'bytes':total,'before':a,'after':b,'result':res}
                        save(label,row)
                        if res['rc']:raise RuntimeError(res.get('failure','client failed'))
                        cp=res['report']
                        assert cp['result']=='pass' and cp['data_transport']=='tcp' and cp['actual_transport']=='v3'
                        assert cp['automatic_tcp_download'] and cp['bytes_transferred']==total and cp['completed_files']==len(sizes[k]) and cp['checksum_algorithm']=='crc32c'
                        assert all(x['data_local_address']==ip(dst) and x['data_peer_address']==ip(src) for x in cp['lane_endpoints'] if x['data_connections'])
                        assert cp['buffered_tmpfs_bytes']==(total if alg=='hcopy' else 0)
                        assert cp['handoff_copy_bytes']==(total if alg=='hcopy' else 0)
                        assert cp['worker_readv_bytes']==(total if alg=='worker' else 0)
                        assert cp['pool_readv_bytes']==(total if alg=='pool' else 0)
                        selected=alg=='handoff' or (alg.startswith('handoff') and alg!='hcopy') or alg=='prep' or (alg=='auto' and dst==2 and k in ('large','double'))
                        assert cp['handoff_readv_bytes']==(total if selected else 0), (label,cp['handoff_readv_bytes'],total)
                        expected_interval=(4 if alg in ('auto','handoff','hcopy','prep') else int(alg.removeprefix('handoff'))) * M if selected or alg=='hcopy' else 0
                        assert cp['receive_handoff_interval_bytes']==expected_interval, (label,cp['receive_handoff_interval_bytes'],expected_interval)
                        if alg in ('auto','off'):
                            assert cp['automatic_tmpfs_handoff_enabled']==(alg=='auto')
                        if alg == 'prep':
                            prepared=sum(int(t.get('mapped_write',{}).get('page_preparation',{}).get('bytes',0) or 0) for t in cp['file_timings'])
                            batches=sum(int(t.get('mapped_write',{}).get('page_preparation',{}).get('batches',0) or 0) for t in cp['file_timings'])
                            assert prepared > 0 and batches > 0, (label, prepared, batches)
                        target=call(dst,check,k,label,True)
                        assert target['hashes']==source['hashes']
                        row.update(target=target,gbps=total*8e-9/res['seconds'])
                        save(label,row)
                        print(round(row['gbps'],3),'Gbps',len(b[src][1]),'sockets',b[dst][0]['rx_out_of_buffer']-a[dst]['rx_out_of_buffer'],'OOB',flush=True)
                        call(dst,drop,label)
                call(src,drop,'src')
                call(src,makedirs)
        print('accepted',count)
    finally:
        try:
            end=save('end',both(snapshot))
            if 'initial' in locals():print('network identical',initial==end)
        finally:
            try:save('clean2',call(2,cleanup))
            finally:
                save('clean1',cleanup())
                ssh.stdin.close()
                ssh.wait(timeout=10)
if __name__=='__main__':
    if not __debug__:raise RuntimeError('checks require Python without -O')
    if H==2:node_worker()
    else:control()
