set -euo pipefail
export CPNETFLUX_RX_VERSION=$V CPNETFLUX_RX_ARTIFACTS="$A" LC_ALL=C
rev=$(git rev-parse HEAD)
test "$rev" = "$(head -1 "$A/$V.id")"
git diff --quiet HEAD
ssh -n r770-2 "cd $U && git diff --quiet HEAD && test \"\$(git rev-parse HEAD)\" = $rev && cat $A/$V.id" | cmp - "$A/$V.id"
sha256sum --quiet -c "$E/$V/binaries"
ssh -n r770-2 "cd $U && sha256sum --quiet -c $E/$V/binaries && cat $E/$V/binaries" | cmp - "$E/$V/binaries"
for h in 1 2;do
  cmd="cd $U && python3 -B -c 'import runpy; p=runpy.run_path(\"$P/run.py\"); assert not p[\"bacs_active\"](), \"BACS active\"; p[\"stats\"].__globals__[\"root\"]=\"/dev/shm\";s=p[\"stats\"](); print(s[\"free\"],s[\"avail\"],s[\"free_2m_units\"]);assert s[\"free\"]>26500000000 and s[\"avail\"]>31000000000' && uptime && ip route get 192.168.100.$((3-h)) from 192.168.100.$h"
  if [ "$h" = 1 ]; then bash -c "$cmd";else ssh -n r770-2 "$cmd";fi
done
echo "ready $V"
