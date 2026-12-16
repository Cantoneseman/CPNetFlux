"""Build paired tables from audited samples.csv. Run after analyze.py."""
import csv
import sys
from collections import defaultdict
from pathlib import Path
from statistics import median

NAMES = {"one": "1 × 1", "large": "1 × 8", "double": "1 × 16",
         "multi": "8 × 1", "wide": "8 × 2"}


def paired(rows, left, right):
    pairs = defaultdict(dict)
    versions = set()
    for row in rows:
        if row["profiled"] == "1":
            continue
        assert row["profiled"] == "0"
        versions.add(row["revision"])
        key = tuple(row[k] for k in ("phase", "work", "src", "batch", "rep"))
        assert row["mode"] not in pairs[key]
        pairs[key][row["mode"]] = row
    assert len(versions) == 1
    groups = defaultdict(list)
    rejected = []
    for key, arms in sorted(pairs.items()):
        assert arms.keys() == {left, right}, key
        cp, handoff = arms[left], arms[right]
        assert all(cp[k] == handoff[k] for k in
                   ("bytes", "files", "list_sha256", "tree_crc", "revision"))
        if cp["exclude"] or handoff["exclude"]:
            rejected.append((key, cp["exclude"], handoff["exclude"]))
            continue
        groups[key[:3]].append((cp, handoff))
    return groups, rejected


def render(rows, title, left, right):
    groups, dropped = paired(rows, left, right)
    lines = ["# " + title, "",
             f"方向按发送端 → 接收端。每格从 {left} 到 {right}。只计同批同向同轮且两侧均合格的配对。"
             "变化取各对速度比减一的中位数，其余取两组各自的中位数。重传和缺缓冲另外报告累计值。", "",
             f"入选 {sum(map(len, groups.values()))} 对，剔除 {len(dropped)} 对。"]
    for key, first, second in dropped:
        lines.append(f"- {' / '.join(key[1:])}，{left} {first or '合格'}，{right} {second or '合格'}")
    for phase, section in [("0", "普通下载"), ("1", "诊断下载")]:
        subset = sorted(((k, v) for k, v in groups.items() if k[0] == phase),
                        key=lambda kv: (kv[0][2], list(NAMES).index(kv[0][1])))
        if not subset:
            continue
        lines += ["", f"## {section}", "",
                  "|文件 × GiB|方向|Gbps|配对变化|胜/对|用时 s|接收进程 CPU 秒/GiB|其中内核秒/GiB|发送窗口受限 %|重传段合计|缺缓冲合计|",
                  "|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|"]
        traces = []
        for (_, work, src), pairs in subset:
            def compare(col, digits=2, agg=median):
                def value(r):
                    if col == "cpu":
                        return float(r["sys_cpu_gib"]) + float(r["user_cpu_gib"])
                    return float(r[col])
                return " → ".join(f"{agg(value(r) for r in arm):.{digits}f}" for arm in zip(*pairs))
            ratios = [float(b["gbps"]) / float(a["gbps"]) - 1 for a, b in pairs]
            top = f"|{NAMES[work]}|R{src} → R{3-int(src)}|"
            lines.append(top + f"{compare('gbps')}|{median(ratios):+.1%}|{sum(v > 0 for v in ratios)}/{len(pairs)}|"
                         f"{compare('seconds')}|{compare('cpu')}|{compare('sys_cpu_gib')}|{compare('rwnd_pct',1)}|"
                         f"{compare('retrans',0,sum)}|{compare('oob',0,sum)}|")
            if phase == "1":
                traces.append(top + f"{compare('minor_pct')}|{compare('handoffs',1)}|{compare('pool_wait_s',5)}|")
        if traces:
            lines += ["", "|文件 × GiB|方向|较少执行节点字节占比 %|交接次数|各通道累计等待 s|",
                      "|---|---|---:|---:|---:|"] + traces
    return "\n".join(lines) + "\n"


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("checks require Python without -O")
    directory = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).parent
    with (directory / "samples.csv").open() as source:
        rows = list(csv.DictReader(source))
    sections = []
    for arms, title in [(("off", "auto"), "安装版自动选择"), (("cp", "handoff"), "显式交接对照")]:
        selected = [r for r in rows if r["mode"] in arms]
        if selected:
            sections.append(render(selected, title, *arms))
    assert all(r["mode"] in ("off", "auto", "cp", "handoff") for r in rows)
    report = "\n".join(sections)
    (directory / "matched.md").write_text(report)
    print(report, end="")
