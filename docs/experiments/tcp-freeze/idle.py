import runpy,sys,json,subprocess,os
sys.path.insert(0,'docs/experiments/receive-capacity')
from measure import command,counters
from pathlib import Path
p=runpy.run_path("docs/experiments/receive-sustain/run.py")
assert not p["bacs_active"]()
p["stats"].__globals__["root"]="/dev/shm"
a=p["stats"]()
s=subprocess.run(command(["sleep","3"]),capture_output=True,text=True,check=True,env=dict(PATH="/usr/bin:/bin",LC_ALL="C"))
b=p["stats"]()
assert sum(b[k]-a[k] for k in ("rx_bytes","tx_bytes"))<65536 and not p["bacs_active"]()
print(json.dumps(counters(s.stderr)))
