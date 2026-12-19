"""Observe current Linux tmpfs quota and test refusal with a sparse source on loopback."""
import ctypes as c
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess as sp
import sys
import tempfile
sys.path.insert(0,'tools/test')
from run_gridftp_data_tls_smoke import free_port
from gridftp_port_window import clamp_passive_data_port_base
from tree_smoke_common import wait_for_control

def quota(root):
    # The lab hosts are x86_64 Linux. quotactl_fd Q_GETQUOTA, user only.
    assert sys.platform=='linux' and platform.machine()=='x86_64'
    fd=os.open(root,os.O_RDONLY|os.O_DIRECTORY)
    try:
        fields=(c.c_uint64*9)()
        libc=c.CDLL(None,use_errno=True)
        if libc.syscall(443,fd,0x80000700,os.geteuid(),c.byref(fields)):
            raise OSError(c.get_errno(),os.strerror(c.get_errno()))
        assert fields[8]&3==3 and fields[0]
        return dict(limit=1024*fields[0],used=fields[2],remaining=max(0,1024*fields[0]-fields[2]),
                    volume=shutil.disk_usage(root).free)
    finally:os.close(fd)

def check(bin):
    os.umask(0o077)
    root=Path('/dev/shm')
    res=quota(root)
    print(json.dumps(res),flush=True)
    env=dict(HOME=os.environ['HOME'],PATH='/usr/bin:/bin',LC_ALL='C')
    with tempfile.TemporaryDirectory(dir=root) as d:
        work=Path(d)
        src=work/'src'
        src.mkdir()
        port=free_port()
        host='127.0.0.1'
        server=[bin/'cpnetflux-gridftp-server','--root',src,'--host',host,'--port',str(port),
                '--data-port-base',str(clamp_passive_data_port_base(free_port())),'--access-policy','read-only']
        with sp.Popen(server,env=env,stdout=sp.DEVNULL,stderr=sp.DEVNULL) as proc:
            try:
                wait_for_control(port)
                for n in (25,32):
                    if n<<30<=res['remaining']:continue
                    folder=src/str(n)
                    folder.mkdir()
                    with (folder/'sparse').open('xb') as f:f.truncate(n<<30)
                    rep=work/f'{n}.json'
                    dest=work/f'out{n}'
                    argv=[bin/'cpnetflux','download','--host',host,'--local-bind-address',host,'--port',str(port),
                          '--source-dir',str(n),'--dest-dir',dest,'--json-summary',rep]
                    done=sp.run(argv,env=env,capture_output=True,timeout=25)
                    assert done.returncode>0
                    data=json.loads(rep.read_text())
                    assert not data['bytes_transferred'] and not data['completed_files']
                    assert not (dest/'sparse').exists() and not list(dest.glob('sparse.part.*'))
                    assert 'quota exceeded' in data['error']['message'],data['error']
                    print(json.dumps(dict(size=n<<30,rc=done.returncode,error=data['error'],published=False,
                          bytes=data['bytes_transferred'],evidence=hashlib.sha256(rep.read_bytes()).hexdigest())))
            finally:
                proc.terminate()
                proc.wait(10)

if __name__=='__main__':
    assert __debug__
    check(Path(sys.argv[1]).resolve())
