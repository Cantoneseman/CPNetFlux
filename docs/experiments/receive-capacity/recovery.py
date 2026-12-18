"""Local correctness check only. Interrupt an owned fresh client and use plain V3 resume."""
from pathlib import Path
import hashlib,json,os,shutil,signal,subprocess as sp,sys,tempfile,time
sys.path.insert(0,'tools/test')
from tree_smoke_common import free_port, wait_for_control
from gridftp_port_window import clamp_passive_data_port_base
from run_v3_interrupted_resume_smoke import manifest_fields
G=1<<30
M=1<<20
def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()
def run(build,dispatch=False,trial=None):
    assert __debug__ and len(os.sched_getaffinity(0))>=16 and shutil.disk_usage('/dev/shm').free>20*G
    with tempfile.TemporaryDirectory(dir='/dev/shm',prefix='cpnetflux-capacity-resume-') as tmp:
        root=Path(tmp)
        folder=root/'server'/'src'
        folder.mkdir(parents=True)
        src=folder/'payload'
        dst=root/'dest'
        dst.mkdir()
        env=dict(PATH=os.defpath)
        with src.open('xb') as f:
            for i in range(8192):
                f.write(i.to_bytes(4,'little')*(M//4))
        sha=digest(src)
        control=str(free_port())
        server=sp.Popen([build/'cpnetflux-gridftp-server','--root',folder.parent,'--host','127.0.0.1',
            '--port',control,'--data-port-base',str(clamp_passive_data_port_base(free_port())),
            '--access-policy','read-only'],env=env|{'CPNETFLUX_EXPERIMENTAL_TCP_TAIL':'forecast' if trial else 'service' if dispatch else 'taper'},
            stdout=sp.DEVNULL,stderr=sp.DEVNULL,stdin=sp.DEVNULL)
        try:
            wait_for_control(int(control))
            summary=root/'summary.json'
            manifest=dst/'payload.cpnetflux.download.manifest'
            def count():
                return len([chunk for chunk in manifest_fields(manifest).get('verified_chunks','').split(',') if chunk])
            command=[build/'cpnetflux','download','--host','127.0.0.1','--local-bind-address','127.0.0.1',
                '--port',control,'--source-dir','src','--dest-dir',dst,'--phase-timing','on','--json-summary',summary]
            trace=(root/'fresh.log').open('w')
            options={'CPNETFLUX_EXPERIMENTAL_PACKED_CHECKPOINT':'1'} if dispatch else {}
            if trial:
                options['CPNETFLUX_EXPERIMENTAL_RX_TRIAL']=trial
            client=sp.Popen(command,env=env|options|{'CPNETFLUX_V3_PROTOCOL_TRACE':'1','CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO':'inline2m',
                'CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME':'populate'},stdout=sp.DEVNULL,stderr=trace,stdin=sp.DEVNULL)
            try:
                deadline=time.monotonic()+30
                while not manifest.is_file() or count()<5376:
                    assert client.poll() is None and time.monotonic()<deadline
                    time.sleep(.003)
                client.terminate()
                assert client.wait(timeout=10)==-signal.SIGTERM
            finally:
                if client.poll() is None:
                    client.kill()
                    client.wait()
                trace.close()
            assert '"range_count":32,' in (root/'fresh.log').read_text()
            saved=count()
            assert 5376<=saved<8192 and manifest_fields(manifest)['state']!='committed'
            assert not (dst/'payload').exists() and not summary.exists()
            time.sleep(.4)
            p=sp.run(command+['--resume'],env=env,capture_output=True,timeout=120,stdin=sp.DEVNULL)
            assert p.returncode==0,p.stderr[-1200:]
            report=json.loads(summary.read_text())
            assert report['resume'] and report['result']=='pass' and report['actual_transport']=='v3'
            assert report['checksum_algorithm']=='crc32c' and report['connections']==8 and report['data_transport']=='tcp'
            assert len(report['file_timings'])==16 and report['completed_files']==1
            assert report['resume_skipped_bytes']==saved*M
            assert manifest_fields(manifest)['state']=='committed'
            assert digest(dst/'payload')==sha
            print(json.dumps(dict(binary=digest(build/'cpnetflux'),bytes=8*G,sha256=sha,
                fresh_ranges=32,interrupted_chunks=saved,resume_ranges=16,resume_skipped=report['resume_skipped_bytes'],
                state='committed',result='pass'),indent=2))
        finally:
            server.terminate()
            server.wait(timeout=10)
if __name__=='__main__':
    assert len(sys.argv)==2 or (len(sys.argv)==3 and sys.argv[2] in ('dispatch','bridgeflow','overlapflow'))
    run(Path(sys.argv[1]).resolve(),len(sys.argv)==3,
        sys.argv[2] if len(sys.argv)==3 and sys.argv[2]!='dispatch' else None)
