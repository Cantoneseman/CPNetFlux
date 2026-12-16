"""Convert the probe outputs to rows and retain symbol-only precise spin paths."""
import csv
import json
import os
from pathlib import Path

base = Path(os.environ.get("CPNETFLUX_RX_ARTIFACTS", "/home/Su/experiments/CPNetFlux/2026-12-16-receive-hotspots"))
out = base / "audit"
out.mkdir(exist_ok=True)
with (out / "partition.csv").open("w") as stream:
    writer = csv.writer(stream, lineterminator="\n")
    fields = ["rep", "mode", "fill_s", "merge_s", "total_gbps", "verified"]
    writer.writerow(["host", "clone_rc", "clone_errno", *fields])
    for host in ("1", "2"):
        first, *lines = (base / ("part" + host + ".log")).read_text().splitlines()
        name, rc, err = first.split()
        assert name == "FICLONERANGE" and len(lines) == 24
        seen = set()
        for line in lines:
            data = dict(x.split("=") for x in line.split())
            assert data["verified"] == "1"
            seen.add((int(data["rep"]), int(data["mode"])))
            writer.writerow([host, rc.split("=")[1], err.split("=")[1], *(data[k] for k in fields)])
        assert seen == {(i, j) for i in range(3) for j in (-4, -1, 2, 3, 4, 5, 6, 8)}
with (out / "spin.csv").open("w") as stream:
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(["batch", "label", "samples", "count", "leaf_to_caller"])
    for row in csv.DictReader((out / "profiles.csv").read_text().splitlines()):
        path = base / (row["batch"] + "-counts") / (row["label"] + ".json")
        data = json.loads(path.read_text())
        assert data["samples"] == int(row["samples"])
        for stack, count in data["spin_paths"].items():
            if all(s.replace("_", "").isalnum() and not s[0].isdigit() for s in stack.split("/")):
                writer.writerow([row["batch"], row["label"], data["samples"], count, stack])
