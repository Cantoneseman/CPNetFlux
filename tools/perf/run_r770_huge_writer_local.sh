#!/usr/bin/env bash
# Run on R770-2 inside an experiment-only mount namespace.
set -euo pipefail
export LC_ALL=C
[[ $# == 2 && $(id -u) == 0 ]]
host_ns=$1
out=$2
uid=$(id -u Su)
gid=$(id -g Su)
[[ "$host_ns" != "$(readlink /proc/self/ns/mnt)" ]]
[[ "$out" =~ ^/home/Su/experiments/CPNetFlux/2026-12-07-r770-8g-range-pwrite-01-local(-[a-z0-9]+)?$ ]]
[[ $(realpath -e "$out") == "$out" && $(stat -c '%u' "$out") == "$uid" && -z $(ls -A "$out") ]]
[[ $(awk '/^MemAvailable:/ {print $2}' /proc/meminfo) -ge 8388608 ]]
[[ $(findmnt -no PROPAGATION --target /dev/shm) == private ]]
bench="$PWD/build/cpnetflux-mapped-cost-bench"
[[ -x "$bench" ]]
mp=$(mktemp -d /dev/shm/cpnetflux-huge-writer-XXXXXXXX)
cleanup() {
    local status=$?
    trap - EXIT
    if mountpoint -q "$mp"; then umount -- "$mp" || exit 1; fi
    rmdir -- "$mp" || exit 1
    printf 'owned_mount_removed=%s\n' "$mp" >&2
    exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
as_su=(/usr/bin/setpriv --reuid "$uid" --regid "$gid" --init-groups --no-new-privs)
record() {
    "${as_su[@]}" /usr/bin/bash -c 'set -C; cat > "$1"' bash "$1"
}
{
    git rev-parse HEAD
    sha256sum "$bench"
    findmnt --target /dev/shm -o TARGET,FSTYPE,PROPAGATION,OPTIONS
    lscpu -e=CPU,CORE,SOCKET,NODE
} | record "$out/preflight.txt"

trial() {
    local label=$1 writer=$2 evidence=$3 started mounted
    started=$(date +%s%N)
    mount -t tmpfs -o "size=3G,uid=$uid,gid=$gid,mode=0700,nosuid,nodev,huge=within_size" \
        cpnetflux-huge-writer "$mp"
    mounted=$(date +%s%N)
    findmnt --mountpoint "$mp" -no OPTIONS | grep -qw 'huge=within_size'
    local -a command=("${as_su[@]}" /usr/bin/taskset -c 16,18,20,22
        "$bench" --directory "$mp" --bytes 2147483648 --workers 4 --frame-bytes 262144
        --profile off --cold-only on --cold-writer "$writer" --external-sha256 on)
    if [[ "$evidence" == trace ]]; then
        # Verified against this R770 kernel BTF and headers (folio arguments, PG_head and order).
        local quoted
        printf -v quoted '%q ' "${command[@]}"
        timeout --signal=INT --kill-after=4 35 bpftrace -q -c "$quoted" -e \
            'kprobe:shmem_add_to_page_cache /comm == "cpnetflux-mappe"/ {
                $folio = (struct folio *)arg0;
                $inode = ((struct address_space *)arg1)->host;
                $order = ($folio->flags.f & 64) ? ($folio->_flags_1 & 255) : 0;
                @folio[$inode->i_sb->s_dev, $inode->i_ino, $order] = count();
            }' 2>&1 | record "$out/$label.txt"
    else
        timeout --kill-after=3 30 "${command[@]}" | record "$out/$label.txt"
    fi
    [[ -z $(ls -A "$mp") ]]
    umount -- "$mp"
    printf 'started_ns=%s\nmounted_ns=%s\nunmounted=1\n' "$started" "$mounted" \
        | record "$out/$label.mount"
    grep -q '"payload_removed":true' "$out/$label.txt"
}
trial a-mmap mmap off
trial a-pwrite pwrite off
trial b-pwrite pwrite off
trial b-mmap mmap off
trial c-mmap mmap off
trial c-pwrite pwrite off
trial evidence-mmap mmap trace
trial evidence-pwrite pwrite trace
# Compare with a separately generated expected byte stream (8 windows per worker).
"${as_su[@]}" python3 - "$out" <<'PY' | record "$out/sha-check.txt"
from pathlib import Path
import hashlib
import re
import sys
out = Path(sys.argv[1])
expected = hashlib.sha256()
for window in range(32):
    pattern = bytes([17 + window // 8 * 31 + window % 97]) * (1 << 20)
    for _ in range(64):
        expected.update(pattern)
for path in sorted(out.glob('*.txt')):
    if path.name in ('preflight.txt', 'sha-check.txt'):
        continue
    values = re.findall(r'^([0-9a-f]{64})  /dev/shm/', path.read_text(), re.MULTILINE)
    if values != [expected.hexdigest()]:
        raise SystemExit(f'SHA mismatch: {path.name} {values}')
    if path.name.startswith('evidence-'):
        import json
        record = next(json.loads(line) for line in path.read_text().splitlines()
                      if line.startswith('{"result":'))
        # Linux dev_t in the kernel uses a 20-bit minor; stat uses userspace encoding.
        import os
        kernel_dev = os.major(record["device"]) << 20 | os.minor(record["device"])
        folios = re.findall(rf'^@folio\[{kernel_dev}, {record["inode"]}, (\d+)\]: (\d+)',
                            path.read_text(), re.MULTILINE)
        if sum((4096 << int(order)) * int(count) for order, count in folios) != record["bytes"]:
            raise SystemExit(f'Incorrect folio coverage for target: {path.name} {folios}')
    print(path.name, values[0])
PY
