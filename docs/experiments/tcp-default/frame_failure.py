"""Stage 3 loopback fault control on R1 only. Never use this environment for performance."""
from pathlib import Path
import os, sys, hashlib, json, subprocess as sp, tempfile
sys.path.insert(0,'tools/test')
from run_cpnetflux_tls_comfort_smoke import wait_server, free_port, clamp_passive_data_port_base
from tree_smoke_common import stop_server

assert __debug__
env = {'PATH':os.defpath,'HOME':os.environ['HOME'],'LC_ALL':'C'}
build = Path(sys.argv[1]).resolve()
shim = Path(sys.argv[2]).resolve(strict=True)
def digest(p):
    with p.open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()

with tempfile.TemporaryDirectory(prefix='cpnetflux-hint-',dir='/dev/shm') as td:
    root=Path(td)
    src=root/'server'/'input'
    src.mkdir(parents=True)
    payload=src/'data'
    size=(256<<20)+113152
    with payload.open('wb') as stream:
        for i in range(256):
            stream.write(bytes([i])*(1<<20))
        stream.write(b'x'*113152)
    reference=digest(payload)
    port=free_port()
    args=['--host','127.0.0.1','--port',str(port)]
    with (root/'server.log').open('wb') as log:
        server=sp.Popen([build/'cpnetflux-gridftp-server',*args,'--root',src.parent,
                         '--access-policy','read-only','--data-port-base',
                         str(clamp_passive_data_port_base(free_port()))],
                        env=env,stdout=log,stderr=log)
    try:
        wait_server(port,root/'unused',False)
        for case in ['standard','denied','explicit']:
            dest=root/case
            summary=root/(case+'.json')
            child=env.copy()
            if case!='standard':
                child['CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME']='populate'
            if case=='denied':
                child.update(LD_PRELOAD=str(shim),CPNETFLUX_TEST_PAGE_FAILURE='1')
            cmd=[build/'cpnetflux','download',*args,'--local-bind-address','127.0.0.1',
                 '--source-dir','input','--dest-dir',dest,'--json-summary',summary]
            p=sp.run(cmd,env=child,capture_output=True,timeout=45)
            assert p.returncode==0,p.stderr[-600:]
            r=json.loads(summary.read_text())
            plan=r['tcp_download_plan']
            denied=p.stderr.count(b'injected page ENOMEM')
            assert r['completed_files']==1 and r['result']=='pass' and r['checksum_algorithm']=='crc32c'
            assert plan['direct_bytes']==r['bytes_transferred']==size and digest(dest/'data')==reference
            assert plan['selected']==('compatible' if case=='standard' else 'explicit')
            assert plan['attempts']==plan['packed_ranges']==0
            if case=='denied':
                assert 0<denied==plan['frame_failures']<=plan['ranges'] and plan['fallback']=='frame-hint-failed'
                assert plan['frame_bytes']==0
            else:
                assert denied==plan['frame_failures']==0 and not plan['fallback']
                assert plan['frame_bytes']==(0 if case=='standard' else size)
            print(json.dumps(dict(test=case,plan=plan,denied=denied,sha256=reference,shim_sha256=digest(shim))),flush=True)
    finally:
        stop_server(server,root/'server.log')
