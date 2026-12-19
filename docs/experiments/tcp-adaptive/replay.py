"""Rebuild the tables from the private dual-host captures. Run in the R1 project root."""
import csv
import filecmp
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent

def compare(src, dst):
    names = {f.name for f in src.glob("*.csv")}
    assert names == {f.name for f in dst.glob("*.csv")}
    for name in names:
        assert filecmp.cmp(src / name, dst / name, shallow=False), (src, name)


def verify(archive, raw, scratch):
    seen = set()
    full = 0
    recovered = 0
    payloads = set()
    for batch in sorted(archive.glob("*/batches.csv")):
        root = batch.parent
        with batch.open() as file:
            rows = list(csv.DictReader(file))
        tags = [r["tag"] for r in rows]
        assert len(set(tags)) == len(tags) and not seen.intersection(tags)
        seen.update(tags)
        version, = set(r["version"] for r in rows)
        name = root.name
        for suffix, path in [("id", raw / (version + ".id")),
                             ("sha256", raw.parent / "freeze" / version / "binaries")]:
            assert filecmp.cmp(archive / "build" / (version + "." + suffix), path, shallow=False)
        out = scratch / name
        subprocess.run([sys.executable, "-B", str(HERE / "verify.py"), str(raw),
                        str(out), version, *tags], check=True)
        compare(root, out)
        if (out / "trials.csv").exists():
            with (out / "trials.csv").open() as file:
                for row in csv.DictReader(file):
                    full += 1
                    payloads.add(row["payload"])
        if (out / "recovery.csv").exists():
            with (out / "recovery.csv").open() as file:
                recovered += len(list(csv.DictReader(file)))
    assert len(payloads) == 1 and recovered == 2
    print(f"Replayed {len(seen)} batches. Full-file checks {full}. Resumed files {recovered}.")
    print(*payloads)


if __name__ == "__main__":
    assert __debug__
    with tempfile.TemporaryDirectory() as out:
        verify(HERE, Path(sys.argv[1]), Path(out))
