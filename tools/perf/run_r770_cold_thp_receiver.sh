#!/usr/bin/env bash
# Invoked only for a fresh owned receiver slot in a private mount namespace.
set -euo pipefail
export LC_ALL=C
printf "stamp_shell_enter=%s\n" "$EPOCHREALTIME" >&2
[[ $# == 9 && $(id -u) == 0 ]]
slot=$1
host_ns=$2
policy=$3
bytes=$4
mode=$5
label=$6
peer=$7
run=$8
started=$9
owner_uid=$(id -u Su)
owner_gid=$(id -g Su)
[[ "$run" =~ ^2026-12-07-r770-cold-thp-admission-01(-ab|-long|-retry|-resume|-short|-short-tls|-short-egress|-egress|-tls-pages|-tls-profile|-tls-profile-retry|-tail-admission|-tail-matrix|-tail-steady|-tail-tls)?$ ]]
[[ "$label" =~ ^r[12]-[0-9]{2}-(never|within|unphased|egress|startup)-baseline$ ]]
[[ "$slot" == "/dev/shm/cpnetflux-s0-$run/$label" ]]
[[ $(realpath -e "$slot") == "$slot" && $(stat -c '%u' "$slot") == "$owner_uid" ]]
[[ $(stat -c '%a' "$slot") == 700 && -z $(ls -A "$slot") ]]
[[ "$policy" == never || "$policy" == within_size ]]
[[ "$bytes" == 1073741824 || "$bytes" == 5368709120 || "$bytes" == 8589934592 ]]
[[ "$mode" == mmap || ( "$mode" == tls && ( "$run" == *-short-tls || "$run" == *-tls-pages || "$run" == *-tls-profile || "$run" == *-tls-profile-retry || "$run" == *-tail-tls ) ) ]]
[[ "$peer" =~ ^[12]$ && "$started" =~ ^[0-9]+$ ]]
[[ "$(readlink /proc/self/ns/mnt)" != "$host_ns" ]]
[[ "$(findmnt -no PROPAGATION --target "$slot")" == private ]]
[[ $(awk '/^MemAvailable:/ {print $2}' /proc/meminfo) -ge $((12 * 1024 * 1024 + bytes / 1024 + 524288)) ]]
mountpoint -q "$slot" && exit 2
trap 'umount -- "$slot"' EXIT
printf "stamp_mount_begin=%s\n" "$EPOCHREALTIME" >&2
mount -t tmpfs -o "size=$((bytes + 536870912)),uid=$owner_uid,gid=$owner_gid,mode=0700,nosuid,nodev,huge=$policy" \
    cpnetflux-cold-receiver "$slot"
printf "stamp_mount_done=%s\n" "$EPOCHREALTIME" >&2
options=$(findmnt --mountpoint "$slot" -no OPTIONS)
[[ "$policy" == never || ",$options," == *,huge=within_size,* ]]
[[ "$policy" != never || ",$options," != *,huge=within_size,* ]]
printf 'owner_uid=%s\nhost=%s\nprivate=%s\nmount_options=%s\n' \
    "$owner_uid" "$host_ns" "$(readlink /proc/self/ns/mnt)" "$options" >&2
unprivileged=(/usr/bin/timeout --kill-after=3 73
    /usr/bin/setpriv --reuid "$owner_uid" --regid "$owner_gid" --init-groups --no-new-privs --
    /usr/bin/env CPNETFLUX_COLD_THP_RUN="$run" /usr/bin/python3 -B)
printf "stamp_before_client=%s\n" "$EPOCHREALTIME" >&2
if [[ "$label" == *-startup-baseline ]]; then
    [[ "$run" == *-tail-admission || "$run" == *-tail-matrix || "$run" == *-tail-steady || "$run" == *-tail-tls ]]
    "${unprivileged[@]}" -S /home/Su/projects/CPNetFlux/tools/perf/r770_timed_client.py \
        "/home/Su/experiments/CPNetFlux/$run/$label.launch.json"
fi
"${unprivileged[@]}" \
    /home/Su/projects/CPNetFlux/tools/perf/run_r770_cold_thp.py node ns-client \
    "$mode" "$label" "$peer" "$options" "$started"
umount -- "$slot"
trap - EXIT
printf 'unmounted=1\n' >&2
