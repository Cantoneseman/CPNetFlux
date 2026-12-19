"""Check the exact launch, order, runtime and paired evidence behind a TCP freeze."""
import csv
import hashlib
import statistics as st
import sys
from pathlib import Path

sys.path.insert(0, 'docs/experiments/tcp-partition')
from audit_tcp import SIZE, M, read, export

ONE, TWO = 'packedsmarttaper', 'packedoverlap6stripetaper'
HINT = 'ingress' + TWO
MODE = {'auto':'auto', ONE:'service', TWO:'stripe', HINT:'ingress'}
PREFIX = 'CPNETFLUX_EXPERIMENTAL_'


def settings(mode):
    if mode == 'auto':
        return {}, {}
    assert mode in (ONE, TWO, HINT)
    sender = {PREFIX + 'TCP_TAIL': 'service' if mode == ONE else 'taper'}
    opts = dict(RX_COUNTS='1', PACKED_CHECKPOINT='1', TMPFS_FRAME='populate',
                TMPFS_LARGE_FOLIO='inline2m' if mode == ONE else 'stripe2m')
    if mode != ONE:
        opts['RX_TRIAL'] = 'overlap6'
    if mode == HINT:
        opts['RX_INGRESS'] = '1'
    return sender, {PREFIX + k:v for k,v in opts.items()}


def program(raw, version, tag, label, src, dst):
    return [str(raw / version / 'bin/cpnetflux'), 'download', '--host', '192.168.100.' + src,
            '--port', '46500', '--local-bind-address', '192.168.100.' + dst, '--source-dir', 'gb25',
            '--dest-dir', '/dev/shm/cpnetflux-rx-' + tag + '/' + label,
            '--json-summary', str(raw / ('rx-' + tag) / (label + '.json'))]


def identity(raw, version, root):
    assert read(root / (version + '.json')) == (raw / (version + '.id')).read_text()
    assert read(root / 'start.json') == read(root / 'end.json')
    for h in '12':
        assert read(root / f'clean{h}.json') == {'tmpfs': True}
    return hashlib.sha256((root / 'start.json').read_bytes()).hexdigest()


def runtime(raw, out, version):
    trials = list(csv.DictReader((out / 'trials.csv').open()))
    plan, changes, compared = [], [], []
    assert trials and len({r['payload'] for r in trials}) == 1
    for tag in sorted(set(v['tag'] for v in trials)):
        assert tag.startswith('bare-freeze-')
        root = raw / ('rx-' + tag)
        snapshot = identity(raw, version, root)
        batch = [x for x in trials if x['tag'] == tag]
        dst, = {x['dst'] for x in batch}
        src = str(3 - int(dst))
        arms = ['auto', ONE] if dst == '1' else ['auto', TWO, HINT]
        assert read(root / 'groups.json') == dict(direction='reverse' if dst == '1' else 'forward',
                                                  groups=['gb25:4:' + ','.join(arms)])
        assert len(batch) == 4 * len(arms)
        order = [read(root / f'order-gb25-{src}-{i}.json')['order'] for i in range(4)]
        assert all(order[i] == order[i+1][::-1] for i in (0,2))
        for x in batch:
            mode = x['mode']
            y = read(root / x['file'])
            report = y['result']['report']
            argv = y['result']['argv']
            env = y['result']['mode_env']
            assert (y['sender_env'], env) == settings(mode)
            assert argv == program(raw, version, tag, y['label'], src, dst)
            assert report['persistent_lane_range_completed'] == [16 if mode == 'auto' else 32]
            assert report['actual_mode'] == 'persistent_tree' and not report['fallback_reason']
            assert report['actual_file_scheduling'] == 'dynamic' and report['data_session_reuse_mode'] == 'tree'
            assert report['data_connect_count'] == 8 and report['automatic_tmpfs_handoff_enabled']
            assert report['handoff_copy_bytes'] == report['receive_handoff_reprobe_interval_bytes'] == 0
            assert report['worker_readv_bytes'] == report['pool_readv_bytes'] == 0
            assert not report['failed_files'] and report['resume_skipped_bytes'] == 0
            policy = report['receiver_policy']
            assert policy['preallocate_mode'] == 'off' and policy['commit_sync_policy'] == 'none'
            assert policy['manifest_flush_interval_chunks'] == 16
            assert policy['range_checkpoint_batch_chunks_effective'] == 256
            if mode != 'auto':
                pages = sorted(y['result']['counts'])
                start = 0
                for i, p in enumerate(pages):
                    units = sum(([10]*8 + [4]*8 + [1]*16)[:i+1])
                    end = SIZE if i == 31 else 2*M*(SIZE*units//(256*M))
                    assert p[0] == i + 1 and p[1] == end - start
                    start = end
                assert start == SIZE
            plan.append(dict(tag=tag, rep=x['rep'], pos=x['position'], dst=dst, arm=MODE[mode],
                lanes=report['connections'], controls=report['control_connect_count'],
                ranges=report['persistent_lane_range_completed'][0], pending=report['data_pending_window'],
                frame=report['data_frame_logical_bytes'], handoff=report['handoff_readv_bytes'],
                interval=report['receive_handoff_interval_bytes'], copied=report['handoff_copy_bytes'],
                checksum=report['checksum_algorithm'], backend=report['checksum_backend'],
                verify=policy['final_verify_policy_effective'], flush=policy['manifest_flush_interval_chunks'],
                checkpoint=policy['range_checkpoint_batch_chunks_effective'], preallocate=policy['preallocate_mode'],
                sync=policy['commit_sync_policy'], server=' '.join(k+'='+v for k,v in sorted(y['sender_env'].items())),
                client=' '.join(k+'='+v for k,v in sorted(env.items())), snapshot=snapshot))
        for index, arm in enumerate(arms):
            for ref in arms[:index]:
                rows = []
                for i in range(4):
                    pair = {v['mode']:v for v in batch if v['rep'] == str(i)}
                    a, b = pair[arm], pair[ref]
                    def delta(k):
                        return float(a[k]) - float(b[k])
                    record = dict(tag=tag, dst=dst, test=MODE[arm], ref=MODE[ref], rep=i,
                                order=' '.join(MODE[m] for m in order[i]),
                                first=int(float(a['position'])<float(b['position'])),
                                benefit_pct=100*delta('gbps')/float(b['gbps']),
                                **{k:delta(k) for k in ('gbps','seconds','with_sha_gbps','cpu_gib','host_cpu_gib',
                                    'faults','major','free_2m','rwnd_pct','rebytes','oob','phy','compact_stall')})
                    rows.append(record)
                assert sum(r['first'] for r in rows) == 2
                changes.extend(rows)
                diff = [v['gbps'] for v in rows]
                compared.append(dict(tag=tag, dst=dst, test=MODE[arm], ref=MODE[ref], wins=sum(q>0 for q in diff),
                    low=min(diff), high=max(diff), sd=st.stdev(diff),
                    **{k:st.median(q[k] for q in rows) for k in ('gbps','benefit_pct','seconds','with_sha_gbps',
                          'cpu_gib','host_cpu_gib','free_2m','rwnd_pct')},
                    **{k+'_sum':int(sum(q[k] for q in rows)) for k in ('rebytes','oob','phy','major')}))
    export(out, dict(runtime=plan, differences=changes, effects=compared))
    print('validated', len(plan), 'launches and',len(changes), 'pairwise effects')


def interruptions(raw, out, version, tags):
    out.mkdir(parents=True, exist_ok=True)
    entries, links = [], []
    for tag in tags:
        assert tag.startswith('recover-freeze-')
        root = raw / ('rx-' + tag)
        snapshot = identity(raw, version, root)
        for path in sorted(root.glob('gb25-?-?-*.json')):
            x = read(path)
            src, dst, mode = str(x['src']), str(x['dst']), x['alg']
            source = read(root / f'gb25-source-{src}.json')
            assert len(source['hashes']) == 1 and source['hashes'] == x['target']['hashes']
            f, r = x['fresh'], x['resumed']
            assert f == read(root / ('interrupted-' + path.name))
            assert f['fresh_argv'] == program(raw,version,tag,path.stem,src,dst)
            assert (x['sender_env'], f['fresh_env']) == (settings(mode)[0], settings(mode)[1] | {'CPNETFLUX_V3_PROTOCOL_TRACE':'1'})
            assert not x['restart_env'] and not r['resume_env']
            assert r['resume_argv'] == f['fresh_argv'] + ['--resume','--phase-timing','on']
            assert f['signal'] == 'SIGTERM' and not f['published_before_resume'] and f['partial_state'] != 'committed'
            assert f['fresh_ranges'] == 32 and r['resume_ranges'] == 16
            assert 0 < f['saved_bytes'] == r['resume_skipped_bytes'] < SIZE
            assert len(f['live_data_ports']) == r['channels'] == f['control_lanes'] == 8
            assert r['resume_skipped_bytes'] + r['bytes_transferred'] == SIZE
            assert f['checkpoint_chunks'] >= 12288 and r['checksum'] == 'crc32c'
            assert r['policy']['manifest_flush_interval_chunks'] == 16
            assert r['policy']['range_checkpoint_batch_chunks_effective'] == 256
            assert r['state'] == 'committed' and r['result'] == 'pass' and x['bytes'] == SIZE
            assert r['transport'] == 'v3' and r['data_transport'] == 'tcp'
            entries.append(dict(tag=tag, dst=dst, arm=MODE[mode], bytes=SIZE, src_hash=source['hashes'][0],
                dst_hash=x['target']['hashes'][0], sha_s=x['target']['seconds'], tail_frame=SIZE%(256<<10),
                partial_chunks=f['checkpoint_chunks'], saved=f['saved_bytes'], skipped=r['resume_skipped_bytes'],
                resumed=r['bytes_transferred'], fresh=f['fresh_ranges'], resume=r['resume_ranges'],
                plain_restart=True, signal=f['signal'], before=f['partial_state'], after=r['state'],
                lanes=r['channels'], checksum=r['checksum'], batch=r['policy']['range_checkpoint_batch_chunks_effective'],
                partial_manifest=f['partial_sha256'], committed_manifest=r['committed_sha256'],
                file=path.name, sha256=hashlib.sha256(path.read_bytes()).hexdigest()))
            for h in '12':
                other = str(3-int(h))
                route = read(root / 'start.json')[h][f'ip route get 192.168.100.{other} from 192.168.100.{h}'].splitlines()[0]
                assert 'dev eno17095np0' in route
                before, after = x['before'][h], x['after'][h][0]
                delta = {k:after[k] - before[k] for k in ('tx_bytes','rx_bytes','rx_out_of_buffer','rx_discards_phy',
                         'rx_crc_errors_phy','tx_errors_phy','tx_discards_phy','pswpin','swapout','oom_kill','softnet')}
                assert delta['tx_bytes' if src==h else 'rx_bytes']>=SIZE and not delta['oom_kill']
                links.append(dict(tag=tag, dst=dst, arm=MODE[mode], host=h, route=route.split(' uid')[0],
                                  snapshot=snapshot, **delta))
    assert sorted(v['arm'] for v in entries)==['ingress','service','stripe']
    export(out,dict(interruptions=entries,restart_links=links))
    print('verified restarts',[(v['arm'],v['saved'],v['skipped'],v['after']) for v in entries])


if __name__ == '__main__':
    assert __debug__
    args = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
    if len(sys.argv)>4:
        interruptions(*args, sys.argv[4:])
    else:
        runtime(*args)
