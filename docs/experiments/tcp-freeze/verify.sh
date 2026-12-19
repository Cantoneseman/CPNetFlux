#!/usr/bin/env bash
# Offline recheck using the R1 artifacts and the R2 perf files. Never reruns a transfer.
set -euo pipefail
cd /home/Su/projects/CPNetFlux
D=/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality
A=$D/artifacts
E=$D/freeze
Z=docs/experiments/tcp-partition
Y=docs/experiments/tcp-freeze
OUT=$(mktemp -d "$E/replay.XXXXXXXX")
echo "Reconstructing summaries under $OUT"
audit() {
    local label=$1 version=$2
    shift 2
    O=$OUT/$label
    python3 -B "$Z/audit_tcp.py" "$A" "$O" "$version" "$@"
}
compare_outputs() {
    local f
    for f in "$Y/$1"/*.csv; do
        cmp "$f" "$OUT/$1/$(basename "$f")"
    done
    echo "$1 matches"
}
check_stage() {
    python3 -B "$Y/phase.py" "$A" "$O"
    python3 -B "$Y/pressure.py" "$O"
}
for v in 6c8a4a76a fc57e070d 1c3811b7f ec51ba02d 6551f86fa; do
    cmp "$Y/build/$v.id" "$A/$v.id"
    cmp "$Y/build/$v.sha256" "$E/$v/binaries"
    ( cd "$A/$v"; tail -n4 "$A/$v.id" | sha256sum -c --quiet )
    ssh -n r770-2 "set -eo pipefail; cd $A/$v; tail -n4 $A/$v.id | sha256sum -c --quiet; cat $A/$v.id" | cmp - "$A/$v.id"
    ssh -n r770-2 "cat $E/$v/binaries" | cmp - "$E/$v/binaries"
    {
        echo "$v R1"
        tail -n3 "$E/$v/ctest.log"
        echo "$v R2"
        ssh -n r770-2 "tail -n3 $E/$v/ctest.log"
    } | cmp - "$Y/build/$v.tests"
done
cmp "$Y/targets/nodes.txt" "$E/nodes.txt"
for v in 6c8a4a76a fc57e070d; do cmp "$Y/build/$v.idle2.json" "$E/$v/idle2.json"; done
audit targets 6c8a4a76a imc-grid2
python3 -B "$Y/placement.py" "$D" "$O" 6c8a4a76a imc-grid2 grid-targets
python3 -B "$Y/ingress.py" "$D" "$O" imc-grid2
compare_outputs targets
audit ingress fc57e070d imc-grid-ingress2
python3 -B "$Y/placement.py" "$D" "$O" fc57e070d imc-grid-ingress2
python3 -B "$Y/ingress.py" "$D" "$O" imc-grid-ingress2
compare_outputs ingress
audit screen fc57e070d bare-freeze-ingress2
python3 -B "$Z/compare.py" "$O"
python3 -B "$Y/ingress.py" "$D" "$O" bare-freeze-ingress2
compare_outputs screen
for label in cut natural; do
    audit "$label" 1c3811b7f "diag-freeze-${label}2"
    python3 -B "$Y/ordinary.py" "$A" "$O"
    python3 -B "$Y/phase.py" "$A" "$O"
    compare_outputs "$label"
done
audit spin 1c3811b7f perfcycles-budget-freeze2
python3 -B "$Y/ordinary.py" "$A" "$O"
python3 -B "$Y/insertion.py" "$A" "$O"
compare_outputs spin
for pair in 'service diag-freeze-service1' 'verify diag-freeze-confirm1'; do
    set -- $pair
    audit "$1" ec51ba02d "$2"
    check_stage
    python3 -B "$Y/decisions.py" "$A" "$O"
    compare_outputs "$1"
done
v=6551f86fa
audit formal "$v" bare-freeze-main1 bare-freeze-main2 bare-freeze-repeat2 bare-freeze-repeat1
python3 -B "$Z/compare.py" "$O"
python3 -B "$Y/ingress.py" "$D" "$O" bare-freeze-main2 bare-freeze-repeat2
python3 -B "$Y/accept.py" "$A" "$O" "$v"
compare_outputs formal
audit diagnostic "$v" diag-freeze-final1 diag-freeze-final2
check_stage
python3 -B "$Y/ingress.py" "$D" "$O" diag-freeze-final2
compare_outputs diagnostic
python3 -B "$Y/accept.py" "$A" "$OUT/restart" "$v" recover-freeze-1 recover-freeze-2
compare_outputs restart
echo "All archived CSVs match"
