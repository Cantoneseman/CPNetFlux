"""Isolated two-host recovery checks, never a timed throughput treatment."""
import hashlib
import json
from pathlib import Path
import re
import signal
import subprocess as sp
import time

SIZE = 25_000_000_000
M = 1 << 20
THRESHOLD = 12_288
MANIFEST = 'f00000.cpnetflux.download.manifest'


def fields(path):
    return dict(row.split('=', 1) for row in path.read_text().splitlines() if '=' in row)


def validate_chunks(meta):
    assert int(meta['total_size']) == SIZE and int(meta['chunk_size']) == M
    assert meta['checksum_algorithm'] == 'crc32c'
    lengths = {}
    for item in meta['verified_chunks'].split(','):
        chunk, start, size, algo, crc = item.split(':')
        pos, length = int(start), int(size)
        assert chunk.isdigit() and pos not in lengths and 0 <= pos < SIZE and pos % M == 0
        assert length == min(M, SIZE - pos) and algo == 'crc32c' and re.fullmatch('[a-f0-9]{8}', crc)
        lengths[pos] = length
    return len(lengths), sum(lengths.values())


def arg(argv, key):
    return argv[argv.index(key) + 1]


def interrupt(argv, opts, observer, clean=False):
    """Stop only our fresh test child after seeing a persisted partial frontier."""
    dest = Path(arg(argv, '--dest-dir'))
    manifest = dest / MANIFEST
    report = Path(arg(argv, '--json-summary'))
    trace = report.with_suffix('.interrupted.log')
    assert not list(dest.iterdir()) and not report.exists()
    assert '--resume' not in argv and '--connections' not in argv
    local, peer = arg(argv, '--local-bind-address'), arg(argv, '--host')
    assert {local, peer} == {'192.168.100.1', '192.168.100.2'}
    if clean:
        assert not any(k.startswith('CPNETFLUX_') for k in opts)
    else:
        opts = opts | {'CPNETFLUX_V3_PROTOCOL_TRACE': '1'}
    with trace.open('xb') as log:
        with sp.Popen(argv, env=opts, stdin=sp.DEVNULL, stdout=sp.DEVNULL, stderr=log) as proc:
            try:
                deadline = time.monotonic() + 60
                while time.monotonic() < deadline and proc.poll() is None:
                    if manifest.is_file():
                        packed = fields(manifest).get('verified_chunks', '')
                        if packed and packed.count(',') + 1 >= THRESHOLD:
                            break
                    time.sleep(.005)
                else:
                    raise AssertionError(('missing partial checkpoint', proc.poll()))
                live = [x for x in observer.snapshot() if x['local_ip'] == local and
                        x['peer_ip'] == peer and x['tcp_state_name'] == 'ESTABLISHED']
                proc.terminate()
                assert proc.wait(timeout=10) == -signal.SIGTERM
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
    data = [x['peer_port'] for x in live if 59000 <= x['peer_port'] < 59016]
    assert len(data) == 8 and sum(x['peer_port'] == int(arg(argv, '--port')) for x in live) == 8
    meta = fields(manifest)
    count, saved = validate_chunks(meta)
    assert THRESHOLD <= count and saved < SIZE and meta['state'] != 'committed'
    assert not (dest / 'f00000').exists() and not report.exists()
    if not clean:
        assert b'"range_count":32,' in trace.read_bytes()
    return dict(fresh_ranges=None if clean else 32, fresh_argv=argv, checkpoint_chunks=count,
                fresh_env={k: v for k, v in opts.items() if k.startswith('CPNETFLUX_')},
                live_data_ports=data, control_lanes=8, local=local, peer=peer, signal='SIGTERM',
                saved_bytes=saved, partial_state=meta['state'], published_before_resume=False,
                partial_sha256=hashlib.sha256(manifest.read_bytes()).hexdigest())


def resume(fresh, env):
    """Both server and client restart with plain V3 arguments and a clean environment."""
    assert not any(k.startswith('CPNETFLUX_') for k in env)
    argv = fresh['fresh_argv'] + ['--resume', '--phase-timing', 'on']
    manifest = Path(arg(argv, '--dest-dir')) / MANIFEST
    assert hashlib.sha256(manifest.read_bytes()).hexdigest() == fresh['partial_sha256']
    summary = Path(arg(argv, '--json-summary'))
    assert not summary.exists()
    p = sp.run(argv, env=env, capture_output=True, stdin=sp.DEVNULL, timeout=180)
    assert p.returncode == 0, p.stderr[-800:]
    r = json.loads(summary.read_text())
    assert r['result'] == 'pass' and r['resume'] and r['resume_skipped_bytes'] == fresh['saved_bytes']
    assert r['actual_transport'] == 'v3' and r['data_transport'] == 'tcp' and not r['fallback_reason']
    assert r['connections'] == 8 and r['checksum_algorithm'] == 'crc32c' and r['compression_policy'] == 'off'
    assert not r['control_tls_verified'] and not r['data_tls_verified']
    assert r['completed_files'] == 1 and not r['failed_files'] and len(r['file_timings']) == 16
    lanes = [e for e in r['lane_endpoints'] if e['data_connections']]
    assert sorted(e['channel_index'] for e in lanes) == list(range(8))
    for lane in lanes:
        for kind in ('control', 'data'):
            assert lane[kind + '_peer_address'] == fresh['peer']
            assert lane[kind + '_local_address'] == fresh['local']
    policy = r['receiver_policy']
    assert policy['final_verify_policy_effective'] == 'verified_chunks'
    assert policy['manifest_flush_interval_chunks'] == 16
    assert policy['range_checkpoint_batch_chunks_effective'] == 256
    meta = fields(manifest)
    assert meta['state'] == 'committed'
    assert (manifest.parent / 'f00000').stat().st_size == SIZE
    return dict(resume_argv=argv, resume_env={}, state=meta['state'], resume_ranges=len(r['file_timings']),
                resume_skipped_bytes=r['resume_skipped_bytes'], bytes_transferred=r['bytes_transferred'],
                checksum=r['checksum_algorithm'], result=r['result'], policy=policy, channels=len(lanes),
                transport=r['actual_transport'], data_transport=r['data_transport'],
                committed_sha256=hashlib.sha256(manifest.read_bytes()).hexdigest())
