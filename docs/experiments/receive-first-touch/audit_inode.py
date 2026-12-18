"""Summarize CPNetFlux local first-write probe results, never as TCP goodput."""
import csv
from pathlib import Path
import statistics
import sys


def audit(path, smoke=False):
    with path.open() as f:
        data = list(csv.DictReader(f))
    n = 1 if smoke else 4
    size = (32 << 20) if smoke else (2 << 30)
    assert len(data) == n * 8
    for arm, files in [('direct', '1'), ('direct', '8'), ('sync', '1'), ('sync', '8')]:
        a = [row for row in data if row['mode'] == arm and row['files'] == files]
        for phase in ('0', '1'):
            b = [r for r in a if r['pass'] == phase]
            assert [int(r['round']) for r in b] == list(range(n))
            if not smoke:
                assert sorted(int(r['position']) for r in b) == list(range(n))
            for r in b:
                assert int(r['bytes']) == size and float(r['seconds']) > 0 and float(r['cpu']) > 0
                assert int(r['major']) >= 0 and int(r['minor']) >= 0
    for i in range(n):
        b = [r for r in data if int(r['round']) == i]
        assert [(int(r['position']), int(r['pass'])) for r in b] == [
            (p, t) for p in range(4) for t in (0, 1)]
        assert all((x['mode'], x['files']) == (y['mode'], y['files']) for x,y in zip(b[::2],b[1::2]))
    for mode in ('direct', 'sync'):
        for phase in ('0', '1'):
            b = [r for r in data if r['mode']==mode and r['pass']==phase]
            shared, separate = ([r for r in b if r['files']==k] for k in ('1', '8'))
            if not smoke:
                assert sum(x['position'] < y['position'] for x,y in zip(shared,separate)) == 2
            median = statistics.median
            def stats(rows):
                return (round(1000*median(float(r['seconds']) for r in rows), 2),
                        round(median(float(r['cpu']) for r in rows)*(1<<30)/size, 4),
                        median(int(r['minor']) for r in rows), sum(int(r['major']) for r in rows))
            changes = [100*(float(y['seconds'])/float(x['seconds'])-1) for x,y in zip(shared,separate)]
            print(path.name, mode, phase, stats(shared), stats(separate),
                  'wall change %', round(median(changes),2), [round(x,2) for x in changes])


if __name__ == '__main__':
    assert __debug__ and len(sys.argv)>1
    for name in sys.argv[1:]:
        path=Path(name)
        audit(path, path.name=='inode-smoke.csv')
