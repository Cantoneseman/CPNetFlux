"""Serial installed CPNetFlux and authenticated Globus tests. Run on R770-1 from project root."""
import os, sys, io, subprocess as sp, json, hashlib, time, re, resource, shutil, shlex
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path as P
os.umask(0o077)
sys.path.insert(0, str(P.cwd()/'tools/perf'))
import r770_annual_optimized_runner as annual
from r770_tcp_diag import SocketDiagObserver
node=annual.node
H=node.HOST
base=P('/home/Su/experiments/CPNetFlux/2026-12-15-receive-compare')
old='2efa6acb1'
# Checkouts are never switched by this runner. Install and compare IDs before starting.
profiles={
    'repeat': ('5e03d98c9', 'one:8:old,cp'),
    'final': ('bfc5d7b5f', 'large:3:old,cp,g1,g4,g8,gt multi:3:old,cp,g4,g8 one:3:old,cp,g1,g4,g8,gt small:3:old,cp,g4 tiny:3:old,cp,g4 mix:3:old,cp,g4 mid:3:old,cp,g4'),
    'confirm': ('ad7565575', 'small:4:old,cp,g1,g4,g8 tiny:4:old,cp,g1,g4,g8 mid:4:old,cp,g1,g4,g8 mix:3:old,cp,g1,g4,g8 one:4:old,cp,g1,g4,g8,gt multi:3:old,cp,g1,g4,g8 large:3:old,cp,g1,g4,g8,gt'),
    'changes': ('ad7565575', 'tiny:6:prior,raw,cp,queued small:6:prior,raw,cp,queued mix:6:old,cp one:6:old,cp large:3:old,cp'),
    'accepted': ('5e03d98c9', 'tiny:3:old,cp,g1,g4,g8 small:3:old,cp,g1,g4,g8 mix:3:old,cp,g1,g4,g8 mid:3:old,cp,g1 one:3:old,cp,g1 multi:3:old,cp,g1,g4 large:3:old,cp,g1'),
}
M=1<<20
G=1024*M
sizes={'tiny':[4096]*1024,'smoke':[16*M+91],'small':[65536]*256,'mid':[64*M]*16,'one':[G],
       'large':[8*G],'multi':[G]*8,'mix':[512*M]+[4*M]*126+[65536]*128}
env={'PATH':'/usr/sbin:/usr/bin:/bin','HOME':os.environ['HOME'],'LC_ALL':'C'}
ip=lambda h:f'192.168.100.{h}'

def output(*args):
    return sp.check_output(args,env=env,text=True).strip()

def init(tag):
    global root,out,obs,servers
    assert re.fullmatch('[a-z0-9-]+',tag)
    out=base/tag
    out.mkdir(mode=0o700)
    root=P('/dev/shm')/('cpnetflux-'+tag)
    root.mkdir(mode=0o700)
    obs=SocketDiagObserver()
    servers={}
    node.ROOT=root
    node.OUT=annual.OUT=out
    node.CRED=out/'credentials'

def snapshot():
    dev='eno17095np0'
    checks=['ip route get '+ip(3-H)+' from '+ip(H),'ip -o link show '+dev,'ethtool -i '+dev,
        'ethtool -g '+dev,'ethtool -l '+dev,'ethtool -k '+dev,'ethtool -c '+dev,
        'ethtool -x '+dev+' | grep -E "^[[:space:]]*[0-9]+:"','tc qdisc show dev '+dev,
        'sysctl net.ipv4.tcp_congestion_control net.ipv4.tcp_rmem net.ipv4.tcp_wmem net.core.rmem_max net.core.wmem_max',
        'findmnt -n -o FSTYPE,OPTIONS /dev/shm','dpkg-query -W globus-gridftp-server-progs globus-gass-copy-progs']
    result={c:output('bash','-eo','pipefail','-c',c) for c in checks}
    assert dev in result[checks[0]] and result[checks[-2]].startswith('tmpfs')
    return result

def ident(v):
    with (base/(v+'.id')).open() as f:
        stamp=f.read()
    b=base/v
    assert json.loads((b/'share/cpnetflux/build-info.json').read_text())['source_revision']==stamp.splitlines()[0]
    for item in stamp.splitlines()[-4:]:
        sha,path=item.split()
        assert hashlib.file_digest((b/path).open('rb'),'sha256').hexdigest()==sha
    assert stamp.startswith(v)
    return stamp

def service(v,port):
    b=base/v/'bin'
    argv=[b/'cpnetflux-gridftp-server','--root',root/'src','--host',ip(H),'--port',str(port),
          '--data-port-base',str(59000+(port-46500)*16),'--access-policy','read-only']
    with (out/(v+'.log')).open('xb') as log:
        proc=sp.Popen(argv,env=env,stdin=sp.DEVNULL,stdout=log,stderr=log)
    servers[v]=proc
    for i in range(80):
        if proc.poll() is not None:break
        if ip(H)+':'+str(port) in output('ss','-Hltn','sport','=',str(port)):return proc.pid
        time.sleep(.05)
    raise RuntimeError('CP listener')

def gsi(action,data):
    if action=='request-cert':return node.request_cert()
    assert action=='install-cert'
    sys.stdin=io.StringIO(json.dumps(data))
    return node.install_cert()

def gridstart():
    previous=node.service_args
    def wide(mode,label):
        args,vars,port=previous(mode,label)
        args[args.index('-port-range')+1]='48000,49023' if H==1 else '49024,50047'
        return args,vars,port
    node.service_args=wide
    return node.service('grid','listener')

def life():
    left=int(output('grid-proxy-info','-f',str(node.CRED/'proxy.pem'),'-timeleft'))
    assert left>600
    return left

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
    assert s['avail']>sum(sizes[k])+4*G and s['free']>sum(sizes[k])+G
    obs.drain_destroy_events()
    return s

def finish():
    after=stats()
    ev=[x for x in obs.drain_destroy_events() if x['local_ip']==ip(H) and x['peer_ip']==ip(3-H)]
    return after,ev

def run(k,label,src,alg,v,port,lanes):
    target=3-src
    grid=alg.startswith('g')
    opts=env.copy()
    if grid:
        single=len(sizes[k])==1
        leaf='/f00000' if single else '/'
        extra=[] if single else ['-r','-cd','-cc',str(4)]
        argv=['globus-url-copy','-dbg','-fast','-p',str(lanes),'-bs','262144','-nodcau',*extra,
            '-ss',node.subject(src),'-ds',node.subject(target),
            f'gsiftp://{ip(src)}:{45581+src}{root}/src/{k}{leaf}',
            f'gsiftp://{ip(target)}:{45581+target}{root}/{label}{leaf}']
        if alg=='gt':argv[1:1]=['-tcp-bs','1048576']
        opts.update(X509_USER_PROXY=str(node.CRED/'proxy.pem'),X509_CERT_DIR=str(node.CRED/'trust'))
    else:
        rep=out/(label+'.json')
        argv=[str(base/v/'bin/cpnetflux'),'download','--host',ip(src),'--port',str(port),
              '--local-bind-address',ip(target),'--source-dir',k,'--dest-dir',str(root/label),
              '--json-summary',str(rep)]
        if alg in ('prior','raw'):opts['CPNETFLUX_SUMMARY_PATH']='original'
        if alg in ('prior','queued'):opts['CPNETFLUX_RECEIVER_PAYLOAD_EXECUTION']='queued'
    before=resource.getrusage(resource.RUSAGE_CHILDREN)
    start=time.monotonic()
    p=sp.run(argv,env=opts,capture_output=True,text=True,errors='replace',timeout=120)
    seconds=time.monotonic()-start
    after=resource.getrusage(resource.RUSAGE_CHILDREN)
    res={'seconds':seconds,'rc':p.returncode,'argv':argv,'client':{k:getattr(after,k)-getattr(before,k)
         for k in ['ru_utime','ru_stime','ru_minflt','ru_majflt','ru_nvcsw','ru_nivcsw']}}
    if grid:
        trace=p.stdout+'\n'+p.stderr
        res['markers']=re.findall(r'\b230 User [A-Za-z0-9_-]+ logged in\b|\b200 (?:Mode set to E|Protection level set to [CP]|DCAU [NAS])\b|\b(?:PROT [CP]|226 Transfer Complete)\b',trace)
        if p.returncode:res['failure']=[x[:180] for x in trace.splitlines() if re.search(r'(?i)error|failed|denied|not found|invalid|^5\d\d',x) and len(x)<400][-10:]
    elif p.returncode:res['failure']=p.stderr[-900:]
    else:res['report']=json.loads(rep.read_text())
    return res

def check(k,label,cp):
    return audit(root/label,k,cp)

def drop(name):
    assert re.fullmatch('[a-z0-9-]+',name)
    shutil.rmtree(root/name)

def cleanup():
    for proc in servers.values():
        if proc.poll() is None:
            proc.terminate()
            try:proc.wait(4)
            except sp.TimeoutExpired:proc.kill();proc.wait()
    node.stop('listener')
    obs.close()
    if node.CRED.exists() and not node.CRED.is_symlink():shutil.rmtree(node.CRED)
    if root.is_dir() and not root.is_symlink():shutil.rmtree(root)
    return dict(tmpfs=not root.exists(),credentials=not node.CRED.exists())


def makedirs():
    (root/'src').mkdir()

def node_worker():
    api={f.__name__:f for f in [init,makedirs,snapshot,stats,ident,service,gsi,gridstart,dataset,prep,finish,run,check,drop,cleanup]}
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
        if 'obs' in globals() and not obs.closed:cleanup()

def control():
    if H!=1 or not __debug__ or len(sys.argv)!=3 or sys.argv[1] not in profiles:
        raise SystemExit('Run on R770-1 with PROFILE and an unused RUN_NAME')
    profile=sys.argv[1]
    tag='rx-'+sys.argv[2]
    opt,series_spec=profiles[profile]
    groups=series_spec.split()
    assert re.fullmatch('[a-z0-9-]+', tag)
    if (base/tag).exists() or (P('/dev/shm')/('cpnetflux-'+tag)).exists():
        raise SystemExit('RUN_NAME already in use')
    grid=any(x.startswith('g') for g in groups for x in g.split(':')[2].split(','))
    versions=[old,opt]
    ports={v:46500+i for i,v in enumerate(versions)}
    script=P(__file__).read_bytes()
    bootstrap='import sys;exec(compile(sys.stdin.buffer.read('+str(len(script))+'),"controller","exec"))'
    ssh=sp.Popen(['ssh','-o','BatchMode=yes','r770-2','cd /home/Su/projects/CPNetFlux && python3 -Bu -c '+shlex.quote(bootstrap)],stdin=sp.PIPE,stdout=sp.PIPE)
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
    init(tag)
    ready=False
    try:
        call(2,init,tag)
        ready=True
        save('profile',profile)
        both(makedirs)
        initial=save('start',both(snapshot))
        pre=save('space',both(stats))
        for x in pre.values():assert x['free']>10*G and x['avail']>16*G
        for v in versions:
            rows=save(v,both(ident,v))
            assert rows[1]==rows[2]
            print(v,both(service,v,ports[v]))
        if grid:
            annual.call=lambda h,action,data=None:call(h,gsi,action,data)
            annual.credentials()
            print('GSI',life(),save('grid',both(gridstart)))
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
            for src in (1,2):
                dst=3-src
                source=save(k+'-source-'+str(src),call(src,dataset,k))
                total=sum(sizes[k])
                for rep in range(int(repeats)):
                    order=algorithms[::1 if (rep+src)%2 else -1]
                    if 'prior' in order:
                        shift=(rep//2)%len(order)
                        order=order[shift:]+order[:shift]
                    for alg in order:
                        count+=1
                        isg=alg.startswith('g')
                        v=old if alg=='old' else opt
                        lanes=4 if alg=='gt' else int(alg[1:]) if isg else 8
                        label=f'{k}-{src}-{rep}-{alg}'
                        print(label,end=' ',flush=True)
                        lifetime=life() if isg else None
                        for attempt in range(360):
                            if ip(2) not in output('ss','-Htn','state','established'):
                                a0=stats()
                                time.sleep(.25)
                                a1=stats()
                                if sum(a1[i]-a0[i] for i in ('tx_bytes','rx_bytes'))<65536:break
                            time.sleep(1)
                        else:raise RuntimeError('shared link busy')
                        a=both(prep,k,label,src)
                        res=call(1 if isg else dst,run,k,label,src,alg,v,ports[v],lanes)
                        time.sleep(.085)
                        b=both(finish)
                        row={'label':label,'src':src,'k':k,'i':rep,'alg':alg,'bytes':total,'life':lifetime,'before':a,'after':b,'result':res}
                        save(label,row)
                        if res['rc']:raise RuntimeError(res.get('failure','client failed'))
                        if isg:
                            assert '200 DCAU N' in res['markers']
                            assert sum('230 User' in x for x in res['markers'])>=2 and '226 Transfer Complete' in res['markers'],res['markers'][:12]
                        else:
                            cp=res['report']
                            assert cp['result']=='pass' and cp['data_transport']=='tcp' and cp['actual_transport']=='v3'
                            assert cp['automatic_tcp_download'] and cp['bytes_transferred']==total and cp['completed_files']==len(sizes[k]) and cp['checksum_algorithm']=='crc32c'
                            assert all(x['data_local_address']==ip(dst) and x['data_peer_address']==ip(src) for x in cp['lane_endpoints'] if x['data_connections'])
                        target=call(dst,check,k,label,not isg)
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
            try:
                if ready:save('clean2',call(2,cleanup))
            finally:
                save('clean1',cleanup())
                ssh.stdin.close()
                ssh.wait(timeout=10)
if __name__=='__main__':
    if not __debug__:raise SystemExit('assertions required')
    if H==2:node_worker()
    else:control()
