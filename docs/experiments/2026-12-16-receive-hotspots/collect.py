"""Re-read only this experiment's process recordings from R1 and R2."""
import os, re, subprocess as sp, sys, json
from pathlib import Path
base=Path(os.environ.get('CPNETFLUX_RX_ARTIFACTS','/home/Su/experiments/CPNetFlux/2026-12-16-receive-hotspots'))
if not re.fullmatch(r"/home/Su/experiments/CPNetFlux/[A-Za-z0-9_-]+",str(base)):
    raise ValueError("expected an experiment directory")
for batch in sys.argv[1:]:
    if not re.fullmatch(r'perf[a-z0-9-]*',batch):
        raise ValueError(batch)
    name='rx-'+batch
    run=base/name
    dst=base/(name+"-counts")
    dst.mkdir(exist_ok=True)
    event='cycles:pp' if batch.startswith('perfcycles') else 'cpu-clock'
    for path in sorted(run.glob('*-[12]-[0-9]*-*.json')):
        row=json.loads(path.read_text())
        if row.get('label')!=path.stem or not re.fullmatch('[a-z0-9-]+',path.stem) or not row["result"]["profile"]:
            raise ValueError(path.name)
        # The .data belongs to the receiving machine.
        cmd=['sudo','-n','/usr/bin/perf','script','-i',str(path.with_suffix('.data')),'-F','comm,event,ip,sym,dso']
        if row['src']==1:cmd=['ssh','-n','-o','BatchMode=yes','r770-2',*cmd]
        with sp.Popen(cmd,stdout=sp.PIPE) as perf:
            output=sp.check_output([sys.executable,'-B',str(Path(__file__).with_name("summarize.py")),event],
                                   stdin=perf.stdout)
            if perf.wait():raise RuntimeError(f"failed to decode {path}")
        target=dst/path.name
        if target.exists() and target.read_bytes()!=output:raise ValueError(f"summary changed for {path}")
        if not target.exists():target.write_bytes(output)
        print(batch,path.stem,json.loads(output)['samples'])
