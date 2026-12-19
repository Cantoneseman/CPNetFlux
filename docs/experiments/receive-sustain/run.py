"""Serial CPNetFlux V3 TCP receive handoff trials from R770-1 project root."""
import threading, struct
import os, sys, subprocess as sp, json, hashlib, time, re, resource, shutil, shlex, random
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path as P
os.umask(0o077)
sys.path.insert(0, str(P.cwd()/'tools/perf'))
import r770_annual_optimized_runner as annual
from r770_tcp_diag import SocketDiagObserver
node=annual.node
H=node.HOST
base=P(os.environ.get('CPNETFLUX_RX_ARTIFACTS','/home/Su/experiments/CPNetFlux/2026-12-17-thread-fault-attribution/artifacts'))
opt=os.environ.get('CPNETFLUX_RX_VERSION', '0f152f9ca')
assert re.fullmatch('[a-f0-9]{9}', opt)
M=1<<20
G=1024*M
sizes={'tiny':[4096]*1024,'smoke':[16*M+91],'small':[65536]*256,'mid':[64*M]*16,'one':[G],
       'm64':[64*M],'m256':[256*M],'g4':[4*G],'plus':[16*G+1],'g25':[25*G],'odd':[20*G+12345],
       'gb25':[25_000_000_000],'double':[16*G],'wide':[2*G]*8,'large':[8*G],'multi':[G]*8,'mix':[512*M]+[4*M]*126+[65536]*128}
env={'PATH':'/usr/sbin:/usr/bin:/bin','HOME':os.environ['HOME'],'LC_ALL':'C'}
ip=lambda h:f'192.168.100.{h}'
def output(*args):
    return sp.check_output(args,env=env,text=True).strip()
def bacs_active():
    # The current BACS driver launches relative script names from its
    # results directory. Ignore unrelated Python services and shell text.
    processes=output('ps','-eo','pid=,comm=,args=').splitlines()
    for line in processes:
        parts=line.split(None,2)
        if len(parts)<3 or not parts[1].lower().startswith('python'):
            continue
        pid,_,args=parts
        if 'receiver.py 33241 33242 33243' in args or '/BACS/' in args:
            return True
        try:
            if '/BACS/' in os.readlink('/proc/'+pid+'/cwd')+'/':
                return True
        except (FileNotFoundError,PermissionError):
            pass
    return False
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
    balance=P('/proc/sys/kernel/numa_balancing')
    result['numa_balancing']=balance.read_text().strip() if balance.exists() else 'unknown'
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
def service(v,port,layout='',measure_service=False):
    if v in servers:
        servers[v].terminate()
        servers[v].wait(5)
    server_env=env.copy()
    if layout=='fine':server_env['CPNETFLUX_TCP_RANGES_PER_CHANNEL']='8'
    if layout=='flat':server_env['CPNETFLUX_TCP_RANGES_PER_CHANNEL']='4'
    if layout in ('taper','service','forecast','delivery'):
        server_env['CPNETFLUX_EXPERIMENTAL_TCP_TAIL']=layout
        if measure_service:
            server_env['CPNETFLUX_EXPERIMENTAL_SERVICE_TRACE']='snapshot' if out.name.startswith('rx-diag-freeze') else '1'

    b=base/v/'bin'
    argv=[b/'cpnetflux-gridftp-server','--root',root/'src','--host',ip(H),'--port',str(port),
          '--data-port-base',str(59000+(port-46500)*16),'--access-policy','read-only']
    with (out/(v+'.log')).open('ab') as log:
        start=log.tell()
        proc=sp.Popen(argv,env=server_env,stdin=sp.DEVNULL,stdout=log,stderr=log)
    servers[v]=proc
    for i in range(80):
        if proc.poll()!=None:break
        if ip(H)+':'+str(port) in output('ss','-Hltn','sport','=',str(port)):
            return dict(pid=proc.pid,start=start,env={k:v for k,v in server_env.items() if k.startswith('CPNETFLUX_')})
        time.sleep(.05)
    raise RuntimeError('CP listener')
def decisions(v,start):
    # A new server process appends to this log per trial. Return only the
    # numeric snapshots of still-unclaimed medium work from this process.
    with (out/(v+'.log')).open('rb') as log:
        log.seek(start)
        return [list(map(int,line.split()[1:])) for line in log if line.startswith(b'CPNETFLUX_DECISION ')]
def stats():
    net=P('/sys/class/net/eno17095np0/statistics')
    s={p.name:int(p.read_text()) for p in net.iterdir()}
    eth=output('ethtool','-S','eno17095np0')
    for name in ('rx_out_of_buffer','rx_discards_phy','tx_discards_phy','rx_crc_errors_phy','tx_errors_phy',
                 'rx_prio0_discards','tx_pause_ctrl_phy','rx_pause_ctrl_phy','tx_global_pause_duration'):
        m=re.search(r'\b'+name+r':\s*(\d+)',eth)
        if m:s[name]=int(m[1])
    assert 'rx_out_of_buffer' in s
    cpu=list(map(int,P('/proc/stat').read_text().splitlines()[0].split()[1:9]))
    s['cpu']=sum(cpu[:3]+cpu[5:8])/os.sysconf('SC_CLK_TCK')
    s['softirq']=cpu[6]/os.sysconf('SC_CLK_TCK')
    s['avail']=int(re.search(r'MemAvailable:\s*(\d+)',P('/proc/meminfo').read_text())[1])*1024
    s['free']=shutil.disk_usage(root).free
    if globals().get('out') and out.name.startswith(('rx-bare-default-general-', 'rx-recover-default-general-')):
        sys.path.insert(0,str(P.cwd()/'docs/experiments/tcp-general'))
        from quota import quota
        s['quota']=quota(root)
    s['swapout']=int(re.search(r'pswpout (\d+)',P('/proc/vmstat').read_text())[1])
    vm=P('/proc/vmstat').read_text()
    for key in ('oom_kill','compact_stall','compact_success','compact_fail','thp_collapse_alloc','thp_collapse_alloc_failed','pgmajfault','pswpin'):
        s[key]=int(re.search(r'^'+key+r' (\d+)',vm,re.M)[1])
    for key in ('numa_hint_faults','numa_hint_faults_local','numa_pages_migrated','pgmigrate_success','pgmigrate_fail'):
        count=re.search(r'^'+key+r' (\d+)',vm,re.M)
        if count:s[key]=int(count[1])
    s['free_2m_units']={fields[1].strip(','):sum(int(n)*(1<<(i-9)) for i,n in enumerate(fields[4:]) if i>=9)
        for fields in map(str.split,P('/proc/buddyinfo').read_text().splitlines()) if fields[3]=='Normal'}
    s['nodes']={p.parent.name:dict(re.findall(r'(MemTotal|MemFree|FilePages|Shmem|AnonPages):\s+(\d+)',p.read_text()))
                for p in P('/sys/devices/system/node').glob('node*/meminfo')}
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
def clock():
    return time.monotonic_ns()
def timeline(stop,src):
    # NETLINK INET_DIAG v4 rqueue,wqueue fields at bytes 56 and 60.
    import r770_tcp_diag as diag
    events=[]
    old=diag.parse_inet_diag_message
    def decode(payload,*args,**kw):
        r=old(payload,*args,**kw)
        r['rq'],r['wq']=struct.unpack_from('=II',payload,56)
        return r
    diag.parse_inet_diag_message=decode
    keys='local_port peer_port socket_cookie rq wq bytes_sent bytes_received bytes_acked retrans_total bytes_retrans busy_time_us rwnd_limited_us snd_wnd rcv_wnd snd_cwnd unacked notsent_bytes rtt_us'.split()
    t=time.monotonic()
    try:
        while not stop.is_set():
            r={'at':clock()}
            flows=obs.snapshot()
            r['until']=clock()
            r['tcp']=[{k:f[k] for k in keys} for f in flows if f['local_ip']==ip(H) and f['peer_ip']==ip(3-H)
                and f['tcp_state']==1 and 59000<=f['local_port' if H==src else 'peer_port']<59016]
            if H!=src:
                r['rx']=int(P('/sys/class/net/eno17095np0/statistics/rx_bytes').read_text())
                r['miss']=int(P('/sys/class/net/eno17095np0/statistics/rx_missed_errors').read_text())
                r['soft']=list(map(int,re.search(r'NET_RX:(.*)',P('/proc/softirqs').read_text())[1].split()))
                r['softnet']=[sum(int(x.split()[i],16) for x in P('/proc/net/softnet_stat').read_text().splitlines()) for i in (1,2)]
                r['cpu']=list(map(int,P('/proc/stat').read_text().splitlines()[0].split()[1:9]))
                r['buddy']={a[1][:-1]:int(a[13])+2*int(a[14]) for a in map(str.split,P('/proc/buddyinfo').read_text().splitlines()) if a[3]=='Normal' and len(a)==15}
                vm=dict(l.split() for l in P('/proc/vmstat').read_text().splitlines())
                r['vm']={k:int(vm[k]) for k in ('thp_collapse_alloc','thp_collapse_alloc_failed','pgfault','compact_stall','compact_fail','compact_success','thp_file_mapped','numa_miss','numa_hit')}
                eth=output('ethtool','-S','eno17095np0')
                r['queues']={k:int(n) for k,n in re.findall(r'\b(rx[0-9]+_bytes|rx_out_of_buffer|rx_buff_alloc_err|rx_discards_phy):\s*(\d+)',eth)}
                assert 'rx_out_of_buffer' in r['queues']
            r['end']=clock()
            events.append(r)
            t+=.05
            stop.wait(max(0,t-time.monotonic()))
    finally:
        diag.parse_inet_diag_message=old
    return events
def prep(k,label,src):
    if H!=src:(root/label).mkdir()
    s=stats()
    need=0 if H==src else sum(sizes[k])
    assert s['avail']>need+4*G and s['free']>need+G
    if 'quota' in s:assert s['quota']['remaining']>need+max(64*M,need//32)
    global obs
    assert obs is None
    obs=SocketDiagObserver()
    obs.drain_destroy_events()
    s['softnet']=sum(int(row.split()[1],16) for row in P('/proc/net/softnet_stat').read_text().splitlines())
    global stop,thread,samples
    stop=thread=samples=None
    if out.name.startswith('rx-diag'):
        stop=threading.Event()
        thread=ThreadPoolExecutor(1)
        samples=thread.submit(timeline,stop,src)
    return s
def finish():
    global obs
    seq=[]
    if stop:
        stop.set()
        thread.shutdown()
        seq=samples.result()
    after=stats()
    after['softnet']=sum(int(row.split()[1],16) for row in P('/proc/net/softnet_stat').read_text().splitlines())
    ev=[x for x in obs.drain_destroy_events() if x['local_ip']==ip(H) and x['peer_ip']==ip(3-H)]
    obs.close()
    obs=None
    return after,ev,seq
def run(k,label,src,alg,v,port):
    target=3-src
    opts=env.copy()
    rep=out/(label+'.json')
    argv=[str(base/v/'bin/cpnetflux'),'download','--host',ip(src),'--port',str(port),
          '--local-bind-address',ip(target),'--source-dir',k,'--dest-dir',str(root/label),
          '--json-summary',str(rep)]
    if alg in ('explicit','four','standalone'):
        assert out.name.startswith('rx-bare-default-general-')
        argv+=['--connections','4' if alg=='four' else '8','--data-transport','tcp','--checksum','crc32c']
        if alg=='standalone':
            argv=[str(base/v/'bin/cpnetflux-tree-download-client'),*argv[2:]]
    if alg in ('compat','performance'):
        assert '-default-' in out.name
        argv+=['--tcp-download-policy','compatible' if alg=='compat' else alg]
    if '-default-' in out.name and alg.endswith('taper'):
        opts['CPNETFLUX_EXPERIMENTAL_RX_COUNTS']='1'
    # Keep existing 50 ms frame counts, with deep profiling only for diagnostics.
    if not out.name.startswith(('rx-bare','rx-recover-freeze-','rx-recover-default-')):
        argv+=['--phase-timing','on']
        opts['CPNETFLUX_TMPFS_WINDOWS']='1'
    if out.name.startswith(('rx-diag','rx-perf')):
        opts['CPNETFLUX_RECEIVER_CPU_PROFILE']='1'
        opts['CPNETFLUX_RECEIVER_PAGE_FAULT_PROFILE']='1'
    if out.name.startswith(('rx-imc-grid','rx-diag-grid')):
        opts['CPNETFLUX_RECEIVER_CPU_PROFILE']='1'
        opts['CPNETFLUX_RECEIVER_PLACEMENT_PROFILE']='1'
    # Explicit trials configure the sender separately from receiver settings.
    if '-partition' in out.name or '-budget' in out.name or '-blend' in out.name or '-grid' in out.name or '-freeze' in out.name:
        if alg!='auto' or not out.name.startswith('rx-bare-freeze'):
            opts['CPNETFLUX_EXPERIMENTAL_RX_COUNTS']='1'
    for arm,fields in [('reserve',('CONSUMER','BUDGET')),('joint',('BLEND','DRAIN','CONSUMER')),('blend',('BLEND',)),
                       ('drain',('DRAIN',)),('place',('CONSUMER',)),('ack',())]:
        if alg.startswith(arm):
            for field in fields:opts['CPNETFLUX_EXPERIMENTAL_RX_'+field]='1'
            alg=alg.removeprefix(arm)
            break
    if alg.startswith('ingress'):
        opts['CPNETFLUX_EXPERIMENTAL_RX_INGRESS']='1'
        alg=alg.removeprefix('ingress')
    if alg.startswith('group'):
        opts['CPNETFLUX_EXPERIMENTAL_RX_ORDINARY_GROUP']='1'
        alg=alg.removeprefix('group')
    if alg.startswith('device'):
        opts['CPNETFLUX_EXPERIMENTAL_RX_DEVICE']='1'
        alg=alg.removeprefix('device')
    else:
        for prefix in ('sync','ahead','demand','probe','block','interleave','local','gate'):
            if alg.startswith(prefix):
                opts['CPNETFLUX_EXPERIMENTAL_RX_TAIL']=prefix
                alg=alg.removeprefix(prefix)
                break
    if alg.startswith('peek'):
        opts['CPNETFLUX_EXPERIMENTAL_RX_LOOKAHEAD']='1'
        alg=alg.removeprefix('peek')
    if alg.endswith(('flat','taper')):
        alg=alg.removesuffix('flat').removesuffix('taper') or 'both'
    if alg.startswith('packed'):
        opts['CPNETFLUX_EXPERIMENTAL_PACKED_CHECKPOINT']='1'
        alg=alg.removeprefix('packed') or 'both'
    alg=alg.removeprefix('smart').removeprefix('forecast') or 'both'
    for trial in ('bridgeflow','overlapflow','overlap4','overlap6','frame4','flow','bridge','batch','overlap'):
        if alg.startswith(trial):
            opts['CPNETFLUX_EXPERIMENTAL_RX_TRIAL']=trial
            alg=alg.removeprefix(trial) or 'both'
            break
    if alg in ('range','match','wait','retry','pressure','swait'):
        opts['CPNETFLUX_EXPERIMENTAL_RX_TRIAL']='wait' if alg=='swait' else alg
        alg='stripe' if alg=='swait' else 'both'
    if alg=='folio':
        opts['CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO']='collapse2m'
    if alg in ('inline','both','fine'):
        opts['CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO']='inline2m'
    if alg=='stripe':
        opts['CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO']='stripe2m'
    if alg=='split':
        opts['CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO']='split2m'
    if alg in ('frame','both','split','fine','stripe'):
        opts['CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME']='populate'
    if alg=='off':
        opts['CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE']='off'
    if out.name.startswith(('rx-recover-freeze-', 'rx-recover-default-')):
        sys.path.insert(0,str(P.cwd()/'docs/experiments/tcp-freeze'))
        from recovery import interrupt
        assert k=='gb25' and H==target and alg in ('stripe','both','auto')
        return interrupt(argv,opts,obs,clean=out.name.startswith('rx-recover-default-'))
    profile=out.name.startswith('rx-perf')
    command=argv
    if profile or out.name.startswith('rx-diagimc'):
        target=['/usr/bin/setpriv','--reuid='+str(os.getuid()),'--regid='+str(os.getgid()),
             '--init-groups','--no-new-privs','/usr/bin/env','-i',
             *(key+'='+value for key,value in opts.items()),*argv]
        if out.name.startswith('rx-diag'):
            events=','.join('uncore_imc/cas_count_'+direction+'_sch'+i+'/' for direction in ('read','write') for i in '01')
            command=['sudo','-n','/usr/bin/perf','stat','-a','--per-socket','-I','50','-x,','-e',events,
                     '-o',str(out/(label+'.imc')),'--',*target]
        elif out.name.startswith('rx-perfstat'):
            command=['sudo','-n','/usr/bin/perf','stat','-x,','-e',
             'minor-faults,major-faults,context-switches,cpu-migrations,cycles,instructions,task-clock,cpu-clock',
             '-o',str(out/(label+'.stat.txt')),'--',*target]
        else:
            command=['sudo','-n','/usr/bin/perf','record','-q','--no-buildid-cache','-F',('149' if '-budget' in out.name else '499'),
             '-e','cycles:pp' if out.name.startswith('rx-perfcycles') else 'cpu-clock:k','-g','-o',str(out/(label+'.data')),'--',*target]
    if out.name.startswith('rx-imc'):
        events=','.join('uncore_imc/cas_count_'+d+'_sch'+i+'/' for d in ('read','write')for i in '01')+',unc_upi_rxl_flits.all_data'
        command=['sudo','-n','/usr/bin/perf','stat','-a','--per-socket','-x,','-e',events,
                 '--','/usr/bin/setpriv','--reuid='+str(os.getuid()),'--regid='+str(os.getgid()),
                 '--init-groups','--no-new-privs','/usr/bin/env','-i',
                 *(key+'='+value for key,value in opts.items()),*argv]
    before=resource.getrusage(resource.RUSAGE_CHILDREN)
    start=time.monotonic()
    p=sp.run(command,env=opts,capture_output=True,text=True,errors='replace',timeout=120)
    seconds=time.monotonic()-start
    after=resource.getrusage(resource.RUSAGE_CHILDREN)
    res={'start':start,'profile':profile,'mode_env':{k:v for k,v in opts.items() if k.startswith('CPNETFLUX_')},'seconds':seconds,'rc':p.returncode,'argv':argv,'client':{k:getattr(after,k)-getattr(before,k)
         for k in ['ru_utime','ru_stime','ru_minflt','ru_majflt','ru_nvcsw','ru_nivcsw']}}
    if out.name.startswith('rx-imc'):res['imc']=p.stderr
    if p.returncode:res['failure']=p.stderr[-900:]
    else:
        res['report']=json.loads(rep.read_text())
        if 'CPNETFLUX_RECEIVER_PLACEMENT_PROFILE' in opts:
            res['placement']=[l.split()[1:] for l in p.stderr.splitlines() if l.startswith('CPNETFLUX_PLACEMENT ')]
            assert sum(int(x[5]) for x in res['placement'])==sum(sizes[k])
            if 'CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO' in opts and opts['CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO']=='stripe2m':
                res['ingress_cost']=[l.split()[1:] for l in p.stderr.splitlines() if l.startswith('CPNETFLUX_INGRESS_COST ')]
                assert sum(int(x[5]) for x in res['ingress_cost'])==sum(sizes[k])
        if 'CPNETFLUX_EXPERIMENTAL_RX_COUNTS' in opts:
            if 'CPNETFLUX_EXPERIMENTAL_RX_ORDINARY_GROUP' in opts:
                res['group']=[l.split()[1:] for l in p.stderr.splitlines() if l.startswith('CPNETFLUX_GROUP ')]
                assert sorted(int(x[0]) for x in res['group'])==list(range(1,33))
            if 'CPNETFLUX_EXPERIMENTAL_RX_INGRESS' in opts:
                res['ingress']=[list(map(int,l.split()[1:])) for l in p.stderr.splitlines() if l.startswith('CPNETFLUX_INGRESS ')]
                assert sorted(x[0] for x in res['ingress'])==list(range(1,33))
            res['counts']=[list(map(int,l.split()[1:])) for l in p.stderr.splitlines() if l.startswith('CPNETFLUX_PAGES ')]
            pages=res['counts']
            assert sorted(x[0] for x in pages)==list(range(1,1+(32 if alg!='auto' else 16))), pages[:2]
            assert sum(x[1] for x in pages)==sum(sizes[k])
            if alg!='auto':
                assert all(x[2]==x[3]//(2*M)+x[4] and x[1]==x[3]+x[5] and x[6]==x[5] and x[7]==0 for x in pages)
    return res
def restart_client(fresh):
    assert out.name.startswith(('rx-recover-freeze-', 'rx-recover-default-'))
    from recovery import resume
    return resume(fresh,env)

def check(k,label,cp):
    return audit(root/label,k,cp)
def supply_control():
    # Test-process memory only. Retain an ordinary bytearray through the group.
    global hold
    assert out.name.startswith('rx-bare-default-supply-')
    start=stats()
    amount=(24 if H==1 else 12)*G
    assert start['avail']>amount+36*G
    hold=[]
    for _ in range(amount//(256*M)):
        if stats()['avail'] < 36*G:break
        hold.append(bytearray(256*M))
    return dict(before=start,after=stats(),allocated=len(hold)*256*M)

def reserve_space():
    # One temporary allocation in our own test directory, never a mount change.
    assert out.name.startswith('rx-bare-default-space-') and H==2
    wanted=shutil.disk_usage(root).free-27_500_000_000
    assert 0<wanted<6*G and stats()['avail']>42*G
    with (root/'headroom').open('xb') as f:os.posix_fallocate(f.fileno(),0,wanted)
def drop(name):
    assert re.fullmatch('[a-z0-9-]+',name)
    shutil.rmtree(root/name)
def cleanup():
    global hold
    hold=None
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
def auto_connections():
    cpus=len(os.sched_getaffinity(0))
    return {'allowed_cpus':cpus,'connections':max(1,min(cpus//2,8))}
def node_worker():
    api={f.__name__:f for f in [clock,init,makedirs,snapshot,stats,ident,auto_connections,service,decisions,dataset,prep,finish,run,restart_client,check,drop,cleanup,bacs_active,reserve_space,supply_control]}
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
    direction=os.environ.get('CPNETFLUX_RX_DIRECTION', '')
    seed=int(os.environ.get('CPNETFLUX_RX_RANDOM_SEED', '20261217'))
    rng=random.Random(seed)
    if direction not in ('forward', 'reverse', 'both'):
        raise ValueError('CPNETFLUX_RX_DIRECTION must be forward, reverse or both')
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
    device=P('/sys/class/net/eno17095np0/statistics')
    def traffic():return sum(int((device/key).read_text()) for key in ('tx_bytes','rx_bytes'))
    quiet_seconds=0
    previous_traffic=traffic()
    bacs_busy=True
    for attempt in range(7200):
        if attempt%5==0:bacs_busy=call(2,bacs_active) or bacs_active()
        established=ip(2) in output('ss','-Htn','state','established')
        current_traffic=traffic()
        if bacs_busy or established or current_traffic-previous_traffic>=65536:
            quiet_seconds=0
        else:
            quiet_seconds+=1
        previous_traffic=current_traffic
        if quiet_seconds>=5:break
        if attempt%30==0:print('waiting for BACS completion and 5 seconds of link idle',flush=True)
        time.sleep(1)
    else:raise RuntimeError('BACS workload or link activity did not end within 2 hours')
    identities={}
    flags=None
    try:
        for v in versions:
            rows=both(ident,v)
            assert rows[1]==rows[2] and rows[1].startswith(v), (v,rows)
            current=rows[1].splitlines()[1:-4]
            assert current and (flags is None or flags==current), (v,flags,current)
            flags=current
            identities[v]=rows[1]
    except Exception:
        ssh.stdin.close()
        ssh.wait(timeout=10)
        raise
    initialized=False
    try:
        init(tag)
        initialized=True
        call(2,init,tag)
        save('groups',{'direction':direction,'groups':groups})
        save('randomization',{'seed':seed,'method':'Williams for multiples of four treatments and repetitions, otherwise shuffled AB then BA'})
        lane_plan=call(2,auto_connections)
        assert lane_plan['connections']==8, ('automatic lane default',lane_plan)
        save('receiver-lanes',{'node':2,**lane_plan})
        both(makedirs)
        initial=save('start',both(snapshot))
        pre=save('space',both(stats))
        for x in pre.values():assert x['free']>17*G and x['avail']>20*G
        for v in versions:save(v,identities[v])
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
            general=tag.startswith('rx-bare-default-general-')
            if general:
                assert k in sizes and set(algorithms)<=set('auto explicit compat performance four standalone'.split())
            assert (general or k in ('double','gb25')) and len(set(algorithms))==len(algorithms)
            assert general or set(algorithms)<=set('compat performance auto folio off inline both frame split fine stripe range match wait swait pressure retry flat taper stripeflat stripetaper matchtaper matchflat retrytaper pressuretaper waittaper swaittaper packedtaper smarttaper packedsmarttaper packedstripetaper smartstripetaper packedsmartstripetaper'.split()) | {
                'packed'+dispatch+trial+layout+'taper'
                for dispatch in ('','smart','forecast')
                for trial in ('','batch','bridge','flow','overlap','bridgeflow','overlapflow','overlap4','overlap6','frame4')
                for layout in ('','stripe')} | {
                prefix+path for prefix in ('group','groupsync','ingressgroup','ingressgroupsync','ingress','ingresssync','reserve','place','drain','blend','joint','ack','peek','device','sync','ahead','demand','probe','block','interleave','local','gate')
                for path in ('packedsmarttaper','packedoverlap6stripetaper')}
            if k=='gb25' and not general:
                assert all(m in ('auto','compat','performance') or m.endswith('taper') for m in algorithms)
            sources=(1,) if direction=='forward' else (2,) if direction=='reverse' else (1,2)
            for src in sources:
                dst=3-src
                if general or tag.startswith('rx-recover-default-general-'):
                    assert not bacs_active() and not call(2,bacs_active) and ip(2) not in output('ss','-Htn','state','established')
                    for state in both(stats).values():
                        assert state['free']>sum(sizes[k])+G and state['avail']>sum(sizes[k])+5*G
                        assert state['quota']['remaining']>sum(sizes[k])+max(64*M,sum(sizes[k])//32)
                source=save(k+'-source-'+str(src),call(src,dataset,k))
                total=sum(sizes[k])
                if tag.startswith('rx-bare-default-supply-'):
                    assert len(groups)==1 and direction in ('forward','reverse')
                    save('supply',call(dst,supply_control))
                for rep in range(int(repeats)):
                    order=algorithms.copy()
                    if len(order)==4 and int(repeats)%4==0:
                        # Williams design. Each treatment occupies each position
                        # once and follows every other treatment exactly once.
                        if rep%4==0:
                            perm=order[:]
                            rng.shuffle(perm)
                        idx=((0,1,3,2),(2,3,1,0),(1,2,0,3),(3,0,2,1))[rep%4]
                        order=[perm[j] for j in idx]
                    elif rep%2==0:
                        rng.shuffle(order)
                        previous=order[:]
                    else:
                        order=previous[::-1]
                    save('order-'+k+'-'+str(src)+'-'+str(rep),{'seed':seed,'order':order})
                    for alg in order:
                        count+=1
                        v=opt
                        label=f'{k}-{src}-{rep}-{alg}'
                        print(label,end=' ',flush=True)
                        # Restart both treatments for the range-size comparison.
                        # Retain identical control and data ports.
                        layout=next((x for x in ('fine','flat','taper') if alg.endswith(x)),'')
                        server=None
                        if '-default-' in tag or any(x.endswith(('fine','flat','taper')) for x in algorithms):
                            dispatch='delivery' if alg.startswith('ack') else 'service' if 'smart' in alg else 'forecast' if 'forecast' in alg else layout
                            server=call(src,service,v,ports[v],dispatch,
                                 dispatch in ('service','forecast','delivery') and not out.name.startswith(('rx-bare','rx-recover-freeze-','rx-recover-default-')))
                        for attempt in range(1200):
                            if not bacs_active() and not call(2,bacs_active) and ip(2) not in output('ss','-Htn','state','established'):
                                a0=stats()
                                time.sleep(1)
                                a1=stats()
                                if sum(a1[i]-a0[i] for i in ('tx_bytes','rx_bytes'))<65536 and not bacs_active() and not call(2,bacs_active):break
                            if attempt%30==0:print('waiting for BACS completion before next sample',flush=True)
                            time.sleep(1)
                        else:raise RuntimeError('BACS workload or shared link remains active')
                        sync=[]
                        for _ in range(7):
                            t0=clock()
                            t1=call(2,clock)
                            t2=clock()
                            sync.append((t2-t0,t1-(t2+t0)//2))
                        if tag.startswith('rx-bare-default-space-'):
                            assert dst==2 and alg=='auto'
                            call(dst,reserve_space)
                        a=both(prep,k,label,src)
                        assert not bacs_active() and not call(2,bacs_active)
                        if tag.startswith(('rx-recover-freeze-', 'rx-recover-default-')):
                            assert k=='gb25' and server and alg in ('auto','packedsmarttaper','packedoverlap6stripetaper','ingresspackedoverlap6stripetaper')
                            fresh=save('interrupted-'+label,call(dst,run,k,label,src,alg,v,ports[v]))
                            plain=call(src,service,v,ports[v])
                            assert not plain['env']
                            time.sleep(1)
                            assert ip(2) not in output('ss','-Htn','state','established')
                            assert not call(2,bacs_active) and not bacs_active()
                            resumed=call(dst,restart_client,fresh)
                            time.sleep(.085)
                            b=both(finish)
                            assert not call(2,bacs_active) and not bacs_active()
                            target=call(dst,check,k,label,True)
                            assert source['hashes']==target['hashes']
                            save(label,dict(label=label,src=src,dst=dst,alg=alg,bytes=total,before=a,after=b,
                                fresh=fresh,resumed=resumed,sender_env=server['env'],restart_env=plain['env'],target=target))
                            print('resume ok',resumed['resume_skipped_bytes'],'bytes skipped, SHA-256',target['hashes'][0],flush=True)
                            call(dst,drop,label)
                            continue
                        res=call(dst,run,k,label,src,alg,v,ports[v])
                        time.sleep(.085)
                        b=both(finish)
                        assert not call(2,bacs_active) and not bacs_active()
                        row={'sync':min(sync),'label':label,'src':src,'k':k,'i':rep,'alg':alg,'layout':layout,'delivery':alg.startswith('ack'),'service':('smart' in alg and not alg.startswith('ack')),'forecast':('forecast' in alg),'bytes':total,'before':a,'after':b,'result':res}
                        if server:
                            row['sender_env']=server['env']
                            if server['env'].get('CPNETFLUX_EXPERIMENTAL_SERVICE_TRACE')=='snapshot':
                                row['decisions']=call(src,decisions,v,server['start'])
                        save(label,row)
                        if res['rc']:raise RuntimeError(res.get('failure','client failed'))
                        cp=res['report']
                        default_run='-default-' in tag and alg in ('auto','compat','performance')
                        lanes=4 if alg=='four' else 8
                        if general:
                            plan=cp['tcp_download_plan']
                            assert not server['env'] and not res['mode_env']
                            assert plan['policy']=={'compat':'compatible','performance':'performance'}.get(alg,'auto')
                            assert plan['collapsed_bytes']+plan['noncollapsed_bytes']==total
                            eligible=alg!='compat' and len(sizes[k])==1 and total>lanes*16*M
                            assert plan['negotiated']==(('service-inline' if dst==1 else 'taper-overlap6') if eligible else 'compatible'),plan
                            if eligible:
                                assert plan['ranges']==lanes*(2 if total<lanes*128*M else 3 if total<lanes*256*M else 4)
                                assert plan['direct_bytes']==plan['scheduled_bytes']==total and 0<plan['split_data_bytes']<=total,plan
                                if alg!='standalone':assert plan['ranges']==plan['packed_ranges']
                            else:assert not plan['attempts'] and not plan['scheduled_bytes']
                            print(plan['negotiated'],plan['fallback'],plan['collapsed_bytes'],end=' ')
                        elif default_run:
                            plan=cp['tcp_download_plan']
                            assert not server['env']
                            if tag.startswith('rx-bare'):assert not res['mode_env']
                            if alg=='compat':assert plan['reason']=='user-compatible'
                            if plan['selected']!='compatible':
                                assert alg in ('auto','performance') and plan['selected']==('service-inline' if dst==1 else 'taper-overlap6')
                                assert plan['ranges']==plan['packed_ranges']==32
                                assert plan['collapsed_bytes']+plan['noncollapsed_bytes']==total
                                assert plan['frame_bytes']<=plan['noncollapsed_bytes']
                                layout='taper'
                            else:assert plan['ranges']==16 and not plan['attempts']
                            print(plan['selected'],plan['reason'],plan['fallback'],plan['collapsed_bytes'],end=' ')
                        if not out.name.startswith('rx-bare'):
                            assert len(cp['file_timings'])=={'fine':64,'flat':32,'taper':32}.get(layout,16)
                            if k=='gb25' and layout=='taper':
                                leases=sorted(cp['file_timings'],key=lambda t:t['range_id'])
                                weights=[10]*8+[4]*8+[1]*16
                                start=0
                                for i,t in enumerate(leases):
                                    end=total if i==31 else (total*sum(weights[:i+1])//(256*M))*(2*M)
                                    assert t['offset']==start and t['length']==end-start
                                    start=end
                            elif layout in ('flat','taper'):
                                expected=[512]*32 if layout=='flat' else [1280]*8+[512]*8+[128]*16
                                assert [z['length']//M for z in sorted(cp['file_timings'],key=lambda x:x['range_id'])]==expected
                        assert cp['result']=='pass' and cp['data_transport']=='tcp' and cp['actual_transport']=='v3'
                        assert cp['connections']==lanes and cp['file_parallelism']==lanes, (label,cp['connections'],cp['file_parallelism'])
                        assert cp['automatic_tcp_download'] and cp['bytes_transferred']==total and cp['completed_files']==len(sizes[k]) and cp['checksum_algorithm']=='crc32c'
                        assert all(x['data_local_address']==ip(dst) and x['data_peer_address']==ip(src) for x in cp['lane_endpoints'] if x['data_connections'])
                        assert cp['buffered_tmpfs_bytes']==0
                        assert cp['worker_readv_bytes']==cp['pool_readv_bytes']==0
                        selected=alg!='off' and dst==2 and not (k=='gb25' and alg=='auto')
                        if default_run:selected=plan['selected']=='taper-overlap6'
                        if general:selected=bool(cp['handoff_readv_bytes'])
                        assert cp['handoff_readv_bytes']==(total if selected else 0)
                        assert cp['receive_handoff_interval_bytes']==(4*M if selected else 0)
                        assert cp['receive_handoff_reprobe_interval_bytes']==0
                        assert all(len(b[h][1])==lanes*2 for h in (1,2))
                        row['swap_pages']=[b[h][0]['swapout']-a[h]['swapout'] for h in (1,2)]
                        assert all(b[h][0]['oom_kill']==a[h]['oom_kill'] for h in (1,2))
                        if k=='gb25' and alg!='standalone':
                            assert b[dst][0]['free']>256*M and b[dst][0]['avail']>3*G
                            assert all(not cp[key] for key in ('control_tls_verified','data_tls_verified'))
                            assert cp['receiver_policy']['manifest_flush_interval_chunks']==16
                            assert cp['receiver_policy']['range_checkpoint_batch_chunks_effective']==256
                        if alg!='off' and not out.name.startswith('rx-bare'):
                            huge=plan['selected']!='compatible' if default_run else alg not in ('frame','auto')
                            pages=[t['mapped_write']['page_preparation'] for t in cp['file_timings']]
                            sums={key:sum(p[key] for p in pages) for key in ('collapse_attempts','collapsed_bytes','failures','bypass_bytes')}
                            row['folio_stats']=sums
                            assert sums['collapsed_bytes']+sums['bypass_bytes']==(total if huge else 0),(label,sums)
                            assert sums['collapse_attempts']==sums['collapsed_bytes']//(2*M)+sums['failures'],(label,sums)
                            assert all(p['collapse_errno'] in (0,11,12) and bool(p['collapse_errno'])==bool(p['failures']) for p in pages)
                            assert all(p['bytes']==p['collapsed_bytes'] and p['bytes']%(2*M)==0 for p in pages)
                            assert sum(t['mapped_write']['direct_received_bytes'] for t in cp['file_timings'])==total
                            if alg not in ('auto','compat','performance','inline','folio'):
                                demand=sum(p.get('demand_bytes',0) for p in pages)
                                if alg.startswith('demand'):
                                    assert demand>0 and not any(p['frame_attempts'] for p in pages)
                                else:assert demand==0
                                assert sum(p['frame_bytes']+p['collapsed_bytes'] for p in pages)+demand==total
                                assert not any(p['frame_failures'] for p in pages)
                            if huge and alg!='folio':
                                if 'overlap' in alg or alg.startswith(('blend','joint')) or (default_run and selected):
                                    assert all(p['inline_batches']+p['ahead_batches']==p['batches'] for p in pages)
                                    if not alg.startswith(('blend','joint')):
                                        assert sum(p['ahead_batches'] for p in pages)>0 or (
                                            default_run and (plan.get('ahead_suppressed') or plan['fallback']))
                                    if 'overlap4' in alg or 'overlap6' in alg:
                                        assert max(p['peak'] for p in pages)<=int(alg.split('overlap')[1][0])
                                else:
                                    assert all(p['inline_batches']==p['batches'] for p in pages)
                                if 'flow' in alg:
                                    assert sum(p['feedback_samples'] for p in pages)>0
                            if alg.removeprefix('ingress').removeprefix('group').startswith(('sync','ahead','demand','probe','block','interleave','local','gate')):
                                cutoff=total//5*4//(2*M)*(2*M)
                                assert all(p['planned_base_offset']==cutoff for p in pages)
                                assert sums['collapsed_bytes']<=cutoff
                                if not sums['failures']:assert sums['collapsed_bytes']==cutoff
                                assert bool(sum(p['ordinary_ahead'] for p in pages))==alg.startswith('ahead')
                            if alg.startswith('device') and selected:
                                print('device leases',sum(t['receive_device_used'] for t in cp['file_timings']),end=' ')
                            assert cp['automatic_tmpfs_handoff_enabled']
                            assert (sums['collapse_attempts']>0 or (default_run and plan['fallback'])) if huge else sums['collapse_attempts']==0
                            print('coverage',round(sums['collapsed_bytes']/total*100,2),'%',end=' ',flush=True)
                        if any(row["swap_pages"]): print("flag swap",row["swap_pages"],flush=True)
                        if alg in ('auto','off'):
                            assert cp['automatic_tmpfs_handoff_enabled']==(alg=='auto')
                        target=call(dst,check,k,label,True)
                        row['verified_seconds']=res['seconds']+target['seconds']
                        assert target['hashes']==source['hashes']
                        row.update(target=target,gbps=total*8e-9/res['seconds'])
                        save(label,row)
                        print(round(row['gbps'],3),'Gbps',len(b[src][1]),'sockets',b[dst][0]['rx_out_of_buffer']-a[dst]['rx_out_of_buffer'],'OOB',flush=True)
                        call(dst,drop,label)
                call(src,drop,'src')
                call(src,makedirs)
        print('accepted',count)
    finally:
        if initialized:
            try:
                end=save('end',both(snapshot))
                if 'initial' in locals():print('network identical',initial==end)
            finally:
                try:save('clean2',call(2,cleanup))
                finally:
                    save('clean1',cleanup())
                    ssh.stdin.close()
                    ssh.wait(timeout=10)
        else:
            ssh.stdin.close()
            ssh.wait(timeout=10)
if __name__=='__main__':
    if not __debug__:raise RuntimeError('checks require Python without -O')
    if H==2:node_worker()
    else:control()
