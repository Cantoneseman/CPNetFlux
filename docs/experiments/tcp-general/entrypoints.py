"""Exercise Linux entry points on loopback. No experimental environment."""
import hashlib
import json
import os
from pathlib import Path
import secrets
import subprocess as sp
import sys
import tempfile
from types import SimpleNamespace
sys.path[:0]=['tools/test','desktop/agent']
from cpnetflux_agent import Agent
from run_cpnetflux_tls_comfort_smoke import generate_cert, free_port, wait_server, clamp_passive_data_port_base

def sha(path):
    with path.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()

def main(bin,work):
    assert __debug__
    os.umask(0o077)
    env={'HOME':os.environ['HOME'],'LC_ALL':'C','PATH':'/usr/bin:/bin'}
    with tempfile.TemporaryDirectory(dir=work) as d,tempfile.TemporaryDirectory(dir='/dev/shm') as m:
        root,ram=Path(d),Path(m)
        src=root/'src'
        src.mkdir()
        file=src/'file'
        with file.open('wb') as f:
            for i in range(513):f.write(bytes([i%256])*(1<<20))
            f.write(b'odd-test-tail')
        digest=sha(file)
        cert,key,token=root/'cert',root/'key',root/'token'
        assert generate_cert(cert,key)
        token.write_text(secrets.token_hex(24)+'\n')
        for secure in (False,True):
            port=free_port()
            bind='127.0.0.1'
            base=clamp_passive_data_port_base(free_port())
            args=[bin/'cpnetflux-gridftp-server','--root',root,'--port',str(port),'--data-port-base',str(base),
                  '--host',bind,'--connections','4','--link-set-max-links','4','--access-policy','read-only']
            if secure:
                args+=['--tls-mode','required','--tls-key-file',key,'--tls-cert-file',cert,'--data-tls-mode','required',
                       '--auth-mode','token','--auth-token-file',token]
            with sp.Popen(args,env=env,stdout=sp.DEVNULL,stderr=sp.DEVNULL) as server:
                try:
                    wait_server(port,cert,secure)
                    for mode in (['desktop','tls-cli'] if secure else ['disk','standalone','overrides','four','two']):
                        dest=(root if mode=='disk' else ram)/mode
                        rep=root/(mode+'.json')
                        command=[bin/'cpnetflux','download','--host',bind,'--port',str(port),'--local-bind-address',bind,
                                 '--source-dir','src','--dest-dir',dest,'--json-summary',rep]
                        if mode=='desktop':
                            a=object.__new__(Agent)
                            a.args=SimpleNamespace(demo=False)
                            a.core_bin_dir=bin
                            a.store={'profiles':{'remote':dict(host=bind,control_port=port,auth_mode='token',
                                     server_name='localhost',ca_path=str(cert),credential_ref='file:'+str(token))},
                                     'network_bindings':{'remote':{'local_bind_addresses':[bind]}}}
                            task=dict(direction='download',policy=dict(a.policy_defaults(),channel_count=4),
                                      source=dict(node_id='remote',path='src'),destination=dict(path=str(dest)),
                                      attempt=dict(attempt_number=1),backend_evidence=dict(event_log=str(root/'events'),summary=str(rep)))
                            command=a.build_real_command(task)
                        elif mode=='tls-cli':
                            command+=['--connections','4','--auth-mode','token','--auth-token-file',token,'--tls-mode','required',
                                      '--data-tls-mode','required','--tls-ca-file',cert,'--tls-server-name','localhost',
                                      '--range-checkpoint-batch-chunks','16']
                        elif mode=='standalone':
                            command=[bin/'cpnetflux-tree-download-client',*command[2:]]
                        elif mode=='overrides':
                            command+=['--connections','4','--tcp-download-policy','performance','--final-verify-policy','full',
                                      '--manifest-flush-interval-chunks','1','--range-checkpoint-batch-chunks','1',
                                      '--commit-sync-policy','fsync_file_and_dir']
                        elif mode in ('four','two'):command+=['--connections','4' if mode=='four' else '2']
                        result=sp.run(command,env=env,capture_output=True,timeout=120)
                        assert result.returncode==0,(mode,result.stderr[-350:])
                        r=json.loads(rep.read_text())
                        pol=r['receiver_policy']
                        p=r['tcp_download_plan']
                        assert r['result']=='pass' and r['actual_transport']=='v3' and r['data_transport']=='tcp'
                        assert r['checksum_algorithm']=='crc32c' and sha(dest/file.name)==digest
                        assert r['control_tls_verified']==r['data_tls_verified']==secure
                        if mode in ('standalone','overrides','desktop','tls-cli'):
                            assert pol['final_verify_policy_effective']=='full'
                        if mode=='overrides':
                            assert pol['commit_sync_policy']=='fsync_file_and_dir'
                            assert pol['manifest_flush_interval_chunks']==pol['range_checkpoint_batch_chunks_effective']==1
                        if secure:
                            assert not p['direct_bytes'] and not p['attempts'] and not p['split_data_bytes']
                            assert r['data_frame_logical_bytes']==262144 and p['negotiated']=='compatible'
                        elif mode=='disk':
                            assert p['negotiated']=='scheduled' and not p['direct_bytes'] and not p['attempts']
                        else:
                            assert p['negotiated'] in ('service-inline','taper-overlap6') and p['direct_bytes']==file.stat().st_size
                        if not secure:assert p['scheduled_bytes']==file.stat().st_size
                        print(json.dumps(dict(mode=mode,sha=digest,lanes=r['file_parallelism'],tls=secure,
                             frame=r['data_frame_logical_bytes'],policy=pol,plan=p)),flush=True)
                finally:
                    server.terminate()
                    server.wait(10)

if __name__=='__main__':main(Path(sys.argv[1]).resolve(),Path(sys.argv[2]).resolve())
