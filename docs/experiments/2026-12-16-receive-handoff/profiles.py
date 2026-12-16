"""Tabulate process cycle samples separately from unprofiled pairs."""
import csv
import json
import sys
from pathlib import Path
from collections import defaultdict

if not __debug__:
    raise RuntimeError("checks require Python without -O")
base = Path(sys.argv[1])
out = base / "audit"
pairs = defaultdict(list)
with (out / "samples.csv").open() as f:
    for row in csv.DictReader(f):
        if row["profiled"] == "1":
            assert row["batch"].startswith("rx-perfcycles") and row["phase"] == "1"
            pairs[row["batch"], row["work"], row["src"], row["rep"]].append(row)
assert pairs
with (out / "profiles.csv").open("w") as f:
    writer = csv.writer(f, lineterminator="\n")
    writer.writerow(["batch", "label", "paired", "samples", "fault", "cache_lock", "quota_lock", "minor_pct",
                     "handoffs", "process_minor_faults", "oob", "retrans"])
    for key, rows in sorted(pairs.items()):
        assert len(rows) == 2 and {r["mode"] for r in rows} == {"cp", "handoff"}
        assert len({r["list_sha256"] for r in rows}) == 1
        valid = int(not any(r["exclude"] for r in rows))
        for r in rows:
            data = json.loads((base / (r["batch"] + "-counts") / (r["label"] + ".json")).read_text())
            samples = data["samples"]
            locks = data["contended"]
            fault = data["exclusive"].get("fault", 0)
            cache = locks["shmem_add_to_page_cache"]
            quota = locks["dquot_add_space"] + locks["__dquot_alloc_space"]
            assert samples > 0 and 0 <= cache + quota <= samples and 0 <= fault <= samples
            writer.writerow([r["batch"], r["label"], valid, samples, fault, cache, quota, r["minor_pct"],
                             r["handoffs"], r["minor_faults"], r["oob"], r["retrans"]])
            print(r["label"], valid, samples, f"{fault/samples:.2%}", f"{cache/samples:.2%}",
                  f"{quota/samples:.2%}", round(float(r["minor_pct"]), 3), r["handoffs"])
