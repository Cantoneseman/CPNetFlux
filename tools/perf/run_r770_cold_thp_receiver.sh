#!/usr/bin/env bash
# Invoked only for a fresh owned receiver slot in a private mount namespace.
set -euo pipefail
export LC_ALL=C
printf "stamp_shell_enter=%s\n" "$EPOCHREALTIME" >&2
[[ $# == 9 && $EUID == 0 ]]
slot=$1
host_ns=$2
policy=$3
bytes=$4
mode=$5
label=$6
peer=$7
run=$8
started=$9
account=$(getent passwd Su)
IFS=: read -r owner_name _ owner_uid owner_gid _ <<< "$account"
[[ "$owner_name" == Su && "$owner_uid" =~ ^[1-9][0-9]*$ && "$owner_gid" =~ ^[0-9]+$ ]]
[[ "$run" =~ ^2026-12-07-r770-cold-thp-admission-01(-ab|-long|-retry|-resume|-short|-short-tls|-short-egress|-egress|-tls-pages|-tls-profile|-tls-profile-retry|-tail-admission|-tail-admission-retry|-tail-matrix|-tail-steady|-tail-tls|-tail-steady-profile|-tail-tls-smoothing|-tail-steady-recheck|-tail-range-diag|-tail-target-vma-diag|-tail-checkpoint-encoding|-tail-checkpoint-reverse|-tail-checkpoint-reverse-retry)?$ || "$run" =~ ^2026-12-08-r770-45g-pacing-clock(-retry|-(ab-|eight-(ab-|850-(profile-|window-)?|800-)?)?[0-9]{2})?$ ]]
[[ "$label" =~ ^r[12]-[0-9]{2}-(never|within|unphased|egress|startup|tlscontrol|cache|compensated|widewindow)-baseline$ ]]
[[ "$slot" == "/dev/shm/cpnetflux-s0-$run/$label" ]]
# Verify the real path with the shell, and combine ownership/mode checks.
original_dir=$PWD
cd -P -- "$slot"
[[ "$PWD" == "$slot" && $(stat -c '%u %a' -- .) == "$owner_uid 700" ]]
shopt -s dotglob nullglob
entries=(*)
[[ ${#entries[@]} == 0 ]]
cd -P -- "$original_dir"
[[ "$policy" == never || "$policy" == within_size ]]
[[ "$bytes" == 1073741824 || "$bytes" == 5368709120 || "$bytes" == 8589934592 ]]
[[ "$mode" == mmap || ( "$mode" == tls && ( "$run" == *-short-tls || "$run" == *-tls-pages || "$run" == *-tls-profile || "$run" == *-tls-profile-retry || "$run" == *-tail-tls || "$run" == *-tail-tls-smoothing ) ) ]]
[[ "$peer" =~ ^[12]$ && "$started" =~ ^[0-9]+$ ]]
private_ns=$(readlink /proc/self/ns/mnt)
[[ "$private_ns" != "$host_ns" ]]
mount_info=$(findmnt -n -o TARGET,PROPAGATION --target "$slot")
read -r existing_mount propagation <<< "$mount_info"
[[ "$existing_mount" != "$slot" && "$propagation" == private ]]
available=
while read -r field value _; do
    if [[ "$field" == MemAvailable: ]]; then
        available=$value
        break
    fi
done < /proc/meminfo
[[ "$available" =~ ^[0-9]+$ && "$available" -ge $((12 * 1024 * 1024 + bytes / 1024 + 524288)) ]]
trap 'umount -- "$slot"' EXIT
printf "stamp_mount_begin=%s\n" "$EPOCHREALTIME" >&2
mount -t tmpfs -o "size=$((bytes + 536870912)),uid=$owner_uid,gid=$owner_gid,mode=0700,nosuid,nodev,huge=$policy" \
    cpnetflux-cold-receiver "$slot"
printf "stamp_mount_done=%s\n" "$EPOCHREALTIME" >&2
options=$(findmnt --mountpoint "$slot" -no OPTIONS)
[[ "$policy" == never || ",$options," == *,huge=within_size,* ]]
[[ "$policy" != never || ",$options," != *,huge=within_size,* ]]
printf 'owner_uid=%s\nhost=%s\nprivate=%s\nmount_options=%s\n' \
    "$owner_uid" "$host_ns" "$private_ns" "$options" >&2
unprivileged=(/usr/bin/timeout --kill-after=3 73
    /usr/bin/setpriv --reuid "$owner_uid" --regid "$owner_gid" --init-groups --no-new-privs --
    /usr/bin/env CPNETFLUX_COLD_THP_RUN="$run" /usr/bin/python3 -B)
printf "stamp_before_client=%s\n" "$EPOCHREALTIME" >&2
if [[ "$label" == *-startup-baseline || "$label" == *-tlscontrol-baseline || "$label" == *-cache-baseline || "$label" == *-compensated-baseline || "$label" == *-widewindow-baseline ]]; then
    [[ "$run" == *-tail-admission || "$run" == *-tail-admission-retry || "$run" == *-tail-matrix || "$run" == *-tail-steady || "$run" == *-tail-tls || "$run" == *-tail-steady-profile || "$run" == *-tail-tls-smoothing || "$run" == *-tail-steady-recheck || "$run" == *-tail-range-diag || "$run" == *-tail-target-vma-diag || "$run" == *-tail-checkpoint-encoding || "$run" == *-tail-checkpoint-reverse || "$run" == *-tail-checkpoint-reverse-retry || "$run" =~ ^2026-12-08-r770-45g-pacing-clock(-retry|-(ab-|eight-(ab-|850-(profile-|window-)?|800-)?)?[0-9]{2})?$ ]]
    timed_client=( "${unprivileged[@]}" -S /home/Su/projects/CPNetFlux/tools/perf/r770_timed_client.py
        "/home/Su/experiments/CPNetFlux/$run/$label.launch.json" )
    if [[ "$run" == *-tail-target-vma-diag ]]; then
        # Only the timed client's descendants enter the trace, and the output is owned by Su.
        printf -v command '%q ' "${timed_client[@]}"
        /usr/bin/bpftrace -q -c "$command" /home/Su/projects/CPNetFlux/tools/perf/r770_target_sched.bt |
            /usr/bin/setpriv --reuid "$owner_uid" --regid "$owner_gid" --init-groups --no-new-privs -- \
                /usr/bin/bash -c 'set -C; cat > "$1"' bash \
                "/home/Su/experiments/CPNetFlux/$run/$label.target-sched.log"
    else
        "${timed_client[@]}"
    fi
fi
"${unprivileged[@]}" \
    /home/Su/projects/CPNetFlux/tools/perf/run_r770_cold_thp.py node ns-client \
    "$mode" "$label" "$peer" "$options" "$started"
umount -- "$slot"
trap - EXIT
printf 'unmounted=1\n' >&2
