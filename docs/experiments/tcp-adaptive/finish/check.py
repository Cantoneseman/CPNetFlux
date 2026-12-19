"""Check stage 3.6 acceptance without treating the supply matrix as a speed reference."""
from pathlib import Path
import csv
import json

HERE = Path(__file__).resolve().parent
REVISION = 'd15c3550c'
GROUPS = ('formal', 'replica', 'supply')


def rows(group, table):
    with (HERE / group / (table + '.csv')).open() as file:
        return list(csv.DictReader(file))


def check():
    hashes, settings, seeds = set(), set(), set()
    for group in GROUPS:
        batches = rows(group, 'batches')
        assert len(batches) == 2 and all(b['version'] == REVISION for b in batches)
        settings.update(b['network'] for b in batches)
        trials = rows(group, 'trials')
        links = rows(group, 'links')
        assert len(links) == 2 * len(trials)
        for link in links:
            for key in ('rx_discards_phy', 'rx_prio0_discards', 'softnet', 'rx_crc_errors_phy',
                        'tx_discards_phy', 'tx_errors_phy', 'pswpin', 'swapout', 'oom_kill'):
                assert int(link[key]) == 0, (group, link['tag'], link['rep'], key)
        for t in trials:
            hashes.add(t['payload'])
            fast = t['mode'] != 'compat'
            threshold = 524288 if t['dst'] == '1' else 393216
            assert int(t['bounded_send_lanes']) == (8 if fast else 0)
            assert int(t['max_send_budget']) == (threshold if fast else 0)
            assert int(t['frame_failures']) == 0
            if fast and group == 'supply':
                assert t['fallback'] == 'collapse-failed' and int(t['failures']) > 0
                assert int(t['frame_bytes']) == int(t['ordinary']) > 0
            elif fast:
                assert not t['fallback'] and int(t['failures']) == 0
                assert int(t['collapsed_bytes']) == 24998051840
        for dst in '12':
            local = [t for t in trials if t['dst'] == dst]
            n = 2 if group == 'supply' else 4
            assert len(local) == 3 * n
            for mode in ('auto', 'performance', 'compat'):
                assert sum(t['mode'] == mode for t in local) == n
            seed, = set(t['seed'] for t in local)
            assert seed not in seeds
            seeds.add(seed)
        if group != 'supply':
            gates = rows(group, 'gates')
            assert len(gates) == 2 and {g['dst'] for g in gates} == {'1', '2'}
            assert all(g['batch_ok'] == 'True' for g in gates)
        print(group, len(trials), 'checked')

    assert len(hashes) == len(settings) == 1
    recovered = rows('resume', 'recovery')
    assert len(recovered) == 2 and {r['dst'] for r in recovered} == {'1', '2'}
    assert all(r['sha256'] in hashes and r['saved'] == r['skipped']
               and r['final'] == 'committed' for r in recovered)
    for label in ('compat1', 'compat2', 'bound1', 'bound2', 'frame'):
        path = HERE / 'build' / (REVISION + '-' + label + '.jsonl')
        records = [json.loads(line) for line in path.read_text().splitlines()]
        assert len(records) == (3 if label == 'frame' else 5 if label.startswith('compat') else 2)
        for r in records:
            p = r['plan']
            assert not any(p[k] for k in ('frame_backpressure_lanes', 'bounded_send_lanes',
                                           'max_send_budget', 'max_notsent_lowat', 'split_data_frames'))
            if label != 'frame':
                assert p['selected'] == 'compatible'
            elif r['test'] == 'denied':
                assert r['denied'] == p['frame_failures'] > 0
                assert p['fallback'] == 'frame-hint-failed'
        print(label, len(records), 'checked')


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Run without Python optimization')
    check()
