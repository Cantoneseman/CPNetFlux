"""Compare an end-of-connection hint with sampled per-read ingress alignment."""
import sys
from pathlib import Path
from collections import defaultdict

sys.path.insert(0, 'docs/experiments/tcp-partition')
from audit_tcp import read, export, G, SIZE

def run(root, out, tags):
    topology = (root / 'freeze' / 'nodes.txt').read_text().splitlines()[4:]
    node = dict(tuple(map(int, r.split(','))) for r in topology)
    values, trial, moves = [], [], []
    for tag in tags:
        for path in sorted((root / 'artifacts' / ('rx-' + tag)).glob('gb25-1-?-*.json')):
            x = read(path)
            meta = dict(tag=tag, rep=x['i'], mode=x['alg'])
            r = x['result']
            endpoints = r['report']['lane_endpoints']
            final = {e['channel_index']: node.get(e['tcp_last_incoming_cpu'], 2) for e in endpoints}
            assert sorted(final) == list(range(8))
            for z in r.get('ingress', []):
                moves.append(dict(**meta, **dict(zip(
                    'lease lane start chosen aligned remote busy moves failed changed active'.split(), z))))
            if 'placement' not in r:
                continue
            costs = sum(float(z[-1]) for z in r['placement'])
            for field in ['placement', 'ingress_cost']:
                if field not in r:
                    continue
                recent = field == 'ingress_cost'
                bins = defaultdict(lambda: [0, 0, 0.0])
                changed = 0
                for lease, lane, execution, last, frames, size, cpu in r[field]:
                    observed = final[int(lane)]
                    if recent and observed != int(last):
                        changed += int(size)
                    key = (int(last) if recent else observed, int(execution), -1 if recent else int(last))
                    v = bins[key]
                    v[0] += int(frames)
                    v[1] += int(size)
                    v[2] += float(cpu)
                assert sum(v[1] for v in bins.values()) == SIZE
                assert abs(sum(v[2] for v in bins.values()) - costs) < 1e-6
                aligned, classified = 0, 0
                group = dict(**meta, scope='post-read' if recent else 'end')
                for (incoming, execution, page), (frames, size, cpu) in sorted(bins.items()):
                    aligned += size * (execution == incoming and incoming < 2)
                    classified += size * (execution < 2 and incoming < 2)
                    values.append(dict(**group, incoming=incoming, execution=execution, page=page,
                                       frames=frames, bytes=size, cpu=cpu, read_gib=cpu*G/size))
                trial.append(dict(**group, gbps=x['gbps'], read_gib=costs*G/SIZE,
                                  aligned_pct=100*aligned/SIZE, unknown_pct=100*(SIZE-classified)/SIZE,
                                  other_than_end=changed if recent else '',
                                  chosen=sum(a[3] for a in r.get('ingress', [])),
                                  moves=sum(a[7] for a in r.get('ingress', [])),
                                  miss=sum(a[8] for a in r.get('ingress', [])),
                                  unavailable=sum(a[6] for a in r.get('ingress', []))))
                if recent:
                    print(tag, x['i'], x['alg'], round(100*aligned/SIZE,2), round(costs*G/SIZE,3),
                          changed, trial[-1]['chosen'], trial[-1]['moves'], trial[-1]['unavailable'])
    export(out, dict(ingress=trial, ingress_cost=values, hints=moves))

if __name__ == '__main__':
    assert __debug__
    run(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3:])
