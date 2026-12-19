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
SIZE=25_000_000_000
def run(build, *, lookahead=False, placement=False, demand=False, joint=False):
    assert __debug__ and len(os.sched_getaffinity(0))>=16 and shutil.disk_usage('/dev/shm').free>2*SIZE+4*G
    with tempfile.TemporaryDirectory(dir='/dev/shm',prefix='cpnetflux-capacity-resume-') as tmp:
        root=Path(tmp)
        folder=root/'server'/'src'
        folder.mkdir(parents=True)
        src=folder/'payload'
        dst=root/'dest'
        dst.mkdir()
        env=dict(PATH=os.defpath)
        with src.open('xb') as f:
            for i in range(SIZE//M):
                f.write(i.to_bytes(4,'little')*(M//4))
            f.write(bytes((n*17+29)%256 for n in range(SIZE%M)))
        assert src.stat().st_size==SIZE
        sha=digest(src)
        control=str(free_port())
        server=sp.Popen([build/'cpnetflux-gridftp-server','--root',folder.parent,'--host','127.0.0.1',
            '--port',control,'--data-port-base',str(clamp_passive_data_port_base(free_port())),
            '--access-policy','read-only'],env=env|{'CPNETFLUX_EXPERIMENTAL_TCP_TAIL':'delivery' if joint else 'taper'},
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
            options={'CPNETFLUX_EXPERIMENTAL_PACKED_CHECKPOINT':'1',
                     'CPNETFLUX_EXPERIMENTAL_RX_TRIAL':'overlap6'}
            if joint:
                for feature in ('DRAIN','CONSUMER','BLEND'):
                    options['CPNETFLUX_EXPERIMENTAL_RX_'+feature]='1'
            if lookahead:
                options['CPNETFLUX_EXPERIMENTAL_RX_LOOKAHEAD']='1'
            if placement or demand:
                options['CPNETFLUX_EXPERIMENTAL_RX_TAIL']='demand' if demand else 'ahead'
            client=sp.Popen(command,env=env|options|{'CPNETFLUX_V3_PROTOCOL_TRACE':'1','CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO':'stripe2m',
                'CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME':'populate'},stdout=sp.DEVNULL,stderr=trace,stdin=sp.DEVNULL)
            threshold=20224 if placement or demand else 12288
            try:
                deadline=time.monotonic()+30
                while not manifest.is_file() or count()<threshold:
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
            assert threshold<=saved<SIZE//M and manifest_fields(manifest)['state']!='committed'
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
            assert (dst/'payload').stat().st_size==SIZE and digest(dst/'payload')==sha
            with src.open('rb') as a, (dst/'payload').open('rb') as b:
                a.seek(SIZE-SIZE%M)
                b.seek(SIZE-SIZE%M)
                assert a.read()==b.read()
            detail = {'lookahead':True} if lookahead else {}
            if placement:detail.update(ordinary_ahead=True)
            if joint:detail.update(joint=True,delivery=True)
            if demand:detail.update(ordinary_demand=True)
            print(json.dumps(dict(**detail,binary=digest(build/'cpnetflux'),bytes=SIZE,tail_frame=SIZE%(256<<10),sha256=sha,
                fresh_ranges=32,interrupted_chunks=saved,resume_ranges=16,resume_skipped=report['resume_skipped_bytes'],
                state='committed',result='pass'),indent=2))
        finally:
            server.terminate()
            server.wait(timeout=10)
if __name__=='__main__':
    if len(sys.argv) not in (2,3) or (len(sys.argv)==3 and sys.argv[2] not in ('--lookahead','--ordinary-ahead','--ordinary-demand','--joint')):
        raise SystemExit('usage: resume25.py build [--lookahead|--ordinary-ahead|--ordinary-demand|--joint]')
    run(Path(sys.argv[1]).resolve(),lookahead='--lookahead' in sys.argv[2:],
        placement='--ordinary-ahead' in sys.argv[2:],demand='--ordinary-demand' in sys.argv[2:],joint='--joint' in sys.argv[2:])
