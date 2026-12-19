"""R2 joint read-cost diagnostics. Run at the project root with python3 -B."""
import hashlib
import json
from collections import defaultdict
from pathlib import Path
import sys

sys.path.insert(0, 'docs/experiments/tcp-partition')
from audit_tcp import counters, export, G, SIZE, read


def aggregate(samples, expected_cpu, info, detail, lanes):
    # A sample's page is the address queried after a successful DATA read.
    bins = defaultdict(lambda: [0, 0, 0.])
    per_lane = defaultdict(lambda: [0, 0, 0.])
    for lease, lane, execution, page, frames, size, cpu in samples:
        assert 0 <= int(lane) < 8 and 0 <= int(execution) < 4 and 0 <= int(page) < 3
        assert int(size) > 0 and int(frames) > 0 and float(cpu) >= 0
        for row in (bins[execution, page], per_lane[lane, execution, page]):
            row[0] += int(frames)
            row[1] += int(size)
            row[2] += float(cpu)
    assert sum(v[1] for v in bins.values()) == SIZE
    assert abs(sum(v[2] for v in bins.values()) - expected_cpu) < 1e-6
    for data, output in ((bins, detail), (per_lane, lanes)):
        for key, (frames, size, cpu) in sorted(data.items()):
            output.append(dict(**info, lane=key[0] if len(key) == 3 else 'all',
                               execution=key[-2], page=key[-1], frames=frames, bytes=size,
                               cpu=cpu, read_gib=cpu * G / size, share_pct=100 * size / SIZE))


def adjusted(totals, idle, seconds):
    values = {k: (n - seconds * idle[k]) * G / SIZE for k, n in totals.items()}
    for suffix in ('read', 'write', 'upi'):
        values[suffix] = sum(v for k, v in values.items() if k.endswith('_' + suffix))
    return values


def run(root, out, version, tags):
    raw = root / 'artifacts'
    evidence = root / 'freeze'
    stamp = (raw / (version + '.id')).read_text()
    idle = read(evidence / version / 'idle2.json')
    samples, detail, lanes = [], [], []
    for tag in tags:
        if tag.startswith('grid'):
            base = evidence / tag
            identity = (base / 'stamp').read_text()
            assert identity.splitlines()[0] == stamp.splitlines()[0]
            assert (evidence / version / 'binaries').read_text().splitlines()[3] in identity
            for p in sorted(base.glob('*-2.json')):
                x = read(p)
                rx, tx = x['rx'], x['tx']
                assert rx['sha256'] == tx['sha256'] and rx['mode'] == tx['mode']
                for h, data in enumerate((tx, rx)):
                    assert data['bytes'] == SIZE and data['lanes'] == 8
                    assert data['transport'] == 'v3_tcp' and data['checksum'] == 'crc32c'
                    assert data['local'] == f'192.168.100.{h+1}' and data['peer'] == f'192.168.100.{2-h}'
                    assert x['before'][h][1] == x['after'][h][1]
                log = p.with_suffix('.imc').read_text()
                # A perf stat interval and stderr can interleave. Reassemble
                # the marker only for the observed split before trailing commas.
                log = log.replace('CPNETFLUX_NUMA,,\n ', ',,\nCPNETFLUX_NUMA ')
                keyed = [v.split()[1:] for v in log.splitlines() if v.startswith('CPNETFLUX_PLACEMENT ')]
                warm = [v.split()[1:] for v in log.splitlines() if v.startswith('CPNETFLUX_WARM ')]
                vm, = [v.split()[1:] for v in log.splitlines() if v.startswith('CPNETFLUX_NUMA ')]
                assert len(vm) == 4 and len(warm) == int(rx['mode'].startswith('stripe'))
                info = dict(tag=tag, rep=x['rep'], mode=rx['mode'])
                aggregate(keyed, rx['read_cpu'], info, detail, lanes)
                start, seconds = rx['until_data_s'], rx['transfer_s']
                rates = counters(log, start, start + seconds)
                net = adjusted({k: v * seconds for k, v in rates.items()}, idle, seconds)
                samples.append(dict(**info, scope='data', seconds=seconds, gbps=rx['gbps'],
                                    until_data=start, prepare=rx['prepare_s'], total_s=start + seconds,
                                    total_gbps=200 / (start + seconds), sha_s=rx['sha_s'],
                                    read_gib=rx['read_cpu'] * G / SIZE, faults=rx['minor_faults'],
                                    warm_hints=warm[0][0] if warm else '', collapsed=warm[0][1] if warm else '',
                                    hints=vm[0], local=vm[1], migrated=vm[2], payload=rx['sha256'],
                                    raw_sha=hashlib.sha256(p.read_bytes()).hexdigest(),
                                    imc_sha=hashlib.sha256(p.with_suffix('.imc').read_bytes()).hexdigest(), **net))
        else:
            base = raw / ('rx-' + tag)
            assert read(base / (version + '.json')) == stamp
            assert read(base / 'start.json') == read(base / 'end.json')
            for p in sorted(base.glob('gb25-1-?-*.json')):
                x = read(p)
                r = x['result']
                assert x['target']['hashes'] == read(base / 'gb25-source-1.json')['hashes']
                info = dict(tag=tag, rep=x['i'], mode=x['alg'])
                cpu = sum(v['receiver_cpu_observation']['direct_cpu_seconds']
                          for v in r['report']['file_timings'])
                aggregate(r['placement'], cpu, info, detail, lanes)
                net = adjusted(counters(r['imc'], interval=False), idle, r['seconds']) if 'imc' in r else {}
                def delta(k):
                    return x['after']['2'][0][k] - x['before']['2'][k]
                samples.append(dict(**info, scope='client', seconds=r['seconds'], gbps=x['gbps'],
                                    read_gib=cpu * G / SIZE, faults=r['client']['ru_minflt'],
                                    collapsed=sum(z[3] for z in r['counts']), hints=delta('numa_hint_faults'),
                                    local=delta('numa_hint_faults_local'), migrated=delta('numa_pages_migrated'),
                                    raw_sha=hashlib.sha256(p.read_bytes()).hexdigest(), **net))
    assert {r['tag'] for r in samples} == set(tags)
    out.mkdir(exist_ok=True, parents=True)
    export(out, dict(traffic=samples, placement=detail, by_lane=lanes))
    for r in samples:
        print(r['tag'], r['rep'], r['mode'], round(r['gbps'], 2), round(r['read_gib'], 3),
              ' '.join(f"{v['execution']}{v['page']}:{v['share_pct']:.1f}%@{v['read_gib']:.3f}"
                       for v in detail if v['tag'] == r['tag'] and v['rep'] == r['rep']
                       and v['mode'] == r['mode'] and v['share_pct'] > .1))


if __name__ == '__main__':
    assert __debug__
    run(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], sys.argv[4:])
