"""Local compatibility checks. No throughput claim or cross-host transfer."""
from pathlib import Path
import os, sys, hashlib, json, subprocess as sp, tempfile
sys.path.insert(0,'tools/test')
from run_cpnetflux_tls_comfort_smoke import generate_cert, mode_config, wait_server, free_port, clamp_passive_data_port_base
from tree_smoke_common import stop_server

env = {'PATH':os.defpath,'HOME':os.environ['HOME'],'LC_ALL':'C'}
assert __debug__
build = Path(sys.argv[1]).resolve()

def digest(p):
    with p.open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()

def check(name, sizes, tls=False, disk=False, extra=()):
    with tempfile.TemporaryDirectory(prefix='cpnetflux-compat-',dir=Path.home() if disk else '/dev/shm') as td:
        root=Path(td)
        src=root/'server'/'input'
        dst=root/'output'
        src.mkdir(parents=True)
        summary=root/'report.json'
        for i,n in enumerate(sizes):
            with (src/str(i)).open('xb') as f:
                # Sparse source for boundary checks only. All bytes traverse V3.
                f.write(b'file-'+str(i).encode())
                f.seek(n-21)
                f.write(bytes(range(21)))
        cert,key=root/'cert',root/'key'
        srv,cli=[],[]
        if tls:
            assert generate_cert(cert,key)
            srv,cli,_,_=mode_config('control-data-tls',cert,key,root/'unused')
        port=free_port()
        args=['--host','127.0.0.1','--port',str(port)]
        path=build/'cpnetflux-gridftp-server'
        with (root/'server.log').open('wb') as log:
            server=sp.Popen([path,*args,'--root',src.parent,'--access-policy','read-only',
                             '--data-port-base',str(clamp_passive_data_port_base(free_port())),*srv],
                             env=env,stdout=log,stderr=log)
        try:
            wait_server(port,cert,tls)
            cmd=[build/'cpnetflux','download',*args,'--local-bind-address','127.0.0.1',
                 '--source-dir','input','--dest-dir',dst,'--json-summary',summary,*cli,*extra]
            p=sp.run(cmd,env=env,capture_output=True,timeout=140)
            assert p.returncode==0,(p.stderr[-800:],(root/'server.log').read_text()[-500:])
            r=json.loads(summary.read_text())
            plan=r['tcp_download_plan']
            assert plan['selected']=='compatible' and not plan['attempts'] and not plan['packed_ranges'],plan
            assert r['result']=='pass' and r['data_transport']=='tcp' and r['actual_transport']=='v3'
            assert r['bytes_transferred']==sum(sizes) and r['completed_files']==len(sizes)
            assert r['checksum_algorithm']=='crc32c'
            assert r['control_tls_verified']==r['data_tls_verified']==tls
            assert r['automatic_tcp_download']==(not tls and not extra)
            if name=='disk-sync':assert r['receiver_policy']['commit_sync_policy']=='fsync_file_and_dir'
            if 'direct_bytes' in plan:
                if name in ('16','16plus'):
                    assert plan['direct_bytes']==sum(sizes)
                    assert plan['reason']==('automatic-handoff' if r['handoff_readv_bytes'] else 'automatic-direct')
                if tls or extra:assert plan['reason']=='manual-profile'
            if name=='multi':assert not r['handoff_readv_bytes']
            if name=='16plus':assert not r['handoff_readv_bytes']
            if name=='16':assert r['handoff_readv_bytes']==(sum(sizes) if len(list(Path('/sys/devices/system/node').glob('node*')))==2 else 0)
            hashes=[digest(src/str(i)) for i in range(len(sizes))]
            assert hashes==[digest(dst/str(i)) for i in range(len(sizes))]
            print(json.dumps(dict(test=name,bytes=sizes,sha256=hashes,plan=plan,client_env=[],server_env=[],
                 automatic=r['automatic_tcp_download'],connections=r['connections'],handoff=r['handoff_readv_bytes'],
                 tls=tls,policy=r['receiver_policy'],fs=sp.check_output(['findmnt','-n','-o','FSTYPE','-T',dst],text=True).strip())), flush=True)
        finally:stop_server(server,root/'server.log')

M=1<<20
if 'boundary' in sys.argv:
    check('16',[16<<30])
    check('16plus',[(16<<30)+1])
else:
    check('multi',[65*M+17,68*M+3,237])
    check('disk-auto',[70*M+173],disk=True)
    check('disk-sync',[69*M+173],disk=True,extra=('--commit-sync-policy','fsync_file_and_dir'))
    check('disk-tls',[67*M+239],tls=True,disk=True)
    check('manual',[81*M+7],extra=('--connections','4','--file-parallelism','4'))
