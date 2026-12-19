set -eo pipefail
cd /home/Su/projects/CPNetFlux
D=/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality; A=$D/artifacts; B=$D/partition; Z=docs/experiments/tcp-partition; L=docs/tasks/cpnetflux-delivery-progress.md; V=$(git rev-parse --short=9 HEAD)
P=docs/experiments/receive-sustain; Y=docs/experiments/tcp-freeze; F=docs/tasks/tcp-freeze.md; E=$D/freeze; U=$(pwd); export P Y F E U D A B Z L V;
source "$Y/preflight.sh"
while [ "$#" -gt 0 ]; do
  name=$1; shift; direction=$1; shift; seed=$1; shift; spec=$1; shift
  test ! -e "$E/$name.log"
  date -u
  echo "[$name] $direction $seed $spec"
  CPNETFLUX_RX_DIRECTION="$direction" CPNETFLUX_RX_RANDOM_SEED="$seed" python3 -Bu "$P/run.py" "$name" "$spec" </dev/null |tee "$E/$name.log"
  grep -q 'network identical True' "$E/$name.log"
  date -u
done
