#!/usr/bin/env bash
# Run from the project root on the receive node. Only the owned path is overmounted.
set -euo pipefail
export LC_ALL=C
if [[ $# != 2 || $(id -u) != 0 ]]; then
    echo 'usage inside sudo unshare --mount --propagation private: script HOST_MNT_NS EVIDENCE' >&2
    exit 2
fi
host_ns=$1
out=$2
owner_uid=$(id -u Su)
owner_gid=$(id -g Su)
[[ "$host_ns" != "$(readlink /proc/self/ns/mnt)" ]]
[[ "$out" =~ ^/home/Su/experiments/CPNetFlux/2026-12-07-r770-cold-thp-admission-01-local(-[a-z0-9]+)?$ ]]
[[ $(realpath -e "$out") == "$out" && $(stat -c '%u' "$out") == "$owner_uid" ]]
[[ -z $(ls -A "$out") ]]
[[ $(awk '/^MemAvailable:/ {print $2}' /proc/meminfo) -ge 18874368 ]]
[[ $(findmnt -no PROPAGATION --target /dev/shm) == private ]]
bench="$PWD/build/cpnetflux-mapped-cost-bench"
[[ -x "$bench" ]]
mp=$(mktemp -d /dev/shm/cpnetflux-cold-thp-XXXXXXXX)
cleanup() {
    local status=$?
    trap - EXIT
    if mountpoint -q "$mp"; then
        umount -- "$mp" || exit 1
    fi
    rmdir -- "$mp" || exit 1
    printf 'owned_mount_removed=%s\n' "$mp" >&2
    exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
run_as_owner=(/usr/bin/setpriv --reuid "$owner_uid" --regid "$owner_gid" --init-groups --no-new-privs)
# Open evidence from the unprivileged identity. O_EXCL via noclobber preserves prior evidence.
record() {
    "${run_as_owner[@]}" /usr/bin/bash -c 'set -C; cat > "$1"' bash "$1"
}
now_ns() { date +%s%N; }
{
    printf 'host=%s\nprivate=%s\n' "$host_ns" "$(readlink /proc/self/ns/mnt)"
    git rev-parse HEAD
    sha256sum "$bench"
    findmnt --target /dev/shm -o TARGET,FSTYPE,PROPAGATION,OPTIONS
    grep '^thp_' /proc/vmstat
} | record "$out/preflight.txt"
trial() {
    local label=$1 policy=$2
    shift 2
    local start mounted launched
    start=$(now_ns)
    mount -t tmpfs -o "size=6G,uid=$owner_uid,gid=$owner_gid,mode=0700,nosuid,nodev,huge=$policy" \
        cpnetflux-cold-thp "$mp"
    mounted=$(now_ns)
    local mount_opts
    mount_opts=$(findmnt --mountpoint "$mp" -no OPTIONS)
    [[ "$policy" == never || ",$mount_opts," == *,huge=within_size,* ]]
    [[ "$policy" != never || ",$mount_opts," != *,huge=within_size,* ]]
    launched=$(now_ns)
    timeout --kill-after=3 40 "${run_as_owner[@]}" /usr/bin/taskset -c 16,18,20,22 \
        "$bench" --directory "$mp" --bytes 5368709120 --workers 4 --frame-bytes 262144 \
        --profile off --cold-only on "$@" | record "$out/$label.jsonl"
    [[ -z $(ls -A "$mp") ]]
    umount -- "$mp"
    printf 'started_ns=%s\nmounted_ns=%s\nlaunch_ns=%s\nmount_options=%s\nunmounted=1\n' \
        "$start" "$mounted" "$launched" "$mount_opts" | record "$out/$label.mount"
}
trial a-never never
trial a-within within_size
trial b-within within_size
trial b-never never
trial c-never never
trial c-within within_size
trial evidence-never never --inspect-pmd on
trial evidence-within within_size --inspect-pmd on
if [[ "$out" == *-aligned ]]; then
    trial evidence-aligned-never never --inspect-pmd on --align-pmd on
    trial evidence-aligned-within within_size --inspect-pmd on --align-pmd on
fi
