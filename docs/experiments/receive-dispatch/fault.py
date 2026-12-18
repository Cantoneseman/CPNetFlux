"""Execute each synthetic schedule in a fresh process and verify the serialized stream."""
import csv
import hashlib
import statistics as st
import subprocess
import sys

assert __debug__
writer = csv.writer(sys.stdout,lineterminator='\n')
writer.writerow(['threads','rep','position','packed','bytes','faults','major','serialize_ms','sha256'])
expected = None
for threads in (1,8):
    groups = [[],[]]
    for rep in range(6):
        for position in range(2):
            packed = (rep+position)%2
            proc = subprocess.run([sys.argv[1],str(threads),str(packed)],capture_output=True,check=True)
            rows = list(csv.reader(proc.stderr.decode().splitlines()))
            assert [int(r[0]) for r in rows]==list(range(96))
            size, faults, major = (sum(int(r[k]) for r in rows) for k in (1,2,3))
            assert size==len(proc.stdout) and major==0
            digest = hashlib.sha256(proc.stdout).hexdigest()
            expected = expected or digest
            assert digest==expected
            ms = sum(float(r[4]) for r in rows)
            groups[packed].append((faults,ms))
            writer.writerow([threads,rep,position,packed,size,faults,major,round(ms,6),digest])
    for packed, obs in enumerate(groups):
        print(threads, packed, [st.median(col) for col in zip(*obs)], file=sys.stderr)
