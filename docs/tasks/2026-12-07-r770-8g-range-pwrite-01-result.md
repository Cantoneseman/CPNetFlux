# R770 8 GiB range timing and cold writer results

Input `8756a3b4cacf5c5afb345e3bbf6527d769af4834`. Scope and gates are in [the task plan](2026-12-07-r770-8g-range-pwrite-01.md).

## Decision

Keep buffered inline mmap on private `huge=within_size` and the existing per-socket pacing ceiling. Reject inline pwrite after the equal-page local comparison. This stage added opt-in measurement and benchmark tools. It has no throughput candidate eligible for a formal 8 GiB matrix. The bidirectional 8 GiB 40 Gbps gate remains open.

## TCP transfers with second-range diagnostics

Both hosts used `4fc00fd817c7ceb8894b7ae52d473dd492ca5d6c`, matching Ninja RelWithDebInfo configurations and matching SHA-256 for server, download and upload binaries. The runner explicitly bound `192.168.100.1/2` and matched all four RSS queues q2–q5, the NIC-local receiver affinity and the 1024/1024 rings. It used 256 KiB DATA, a 1 MiB SO_RCVBUF request, 1.5 GB/s application cap per lane, the existing 2 GB/s per-socket kernel ceiling, buffered inline mmap, cold private tmpfs, no compression, CRC32C 1 MiB chunks and 16-chunk checkpoints.

| Order | Direction | Whole task | Rate | Error gate | Gap to 40 Gbps |
| --- | --- | ---: | ---: | --- | ---: |
| 1 | R770-1 → R770-2 | 1.802846 s | 38.117 Gbps | Pass | +84.9 ms |
| 2 | R770-2 → R770-1 | 1.654387 s | 41.538 Gbps | Pass | −63.6 ms |

Each transfer completed V3 with 8,192 verified chunks and the independent target SHA-256 `9e512a27872c981ec96a12dc2fa59065ce2a1850ecb2a4580b992c116847412a`. NIC errors, missed and out-of-buffer deltas were zero on both hosts for both runs. Terminal observations for all tracked test sockets had zero retransmissions, with zero observer event loss. Host-wide TCP retransmission deltas were R1/R2 `+1/0` for forward and `+5/+1` for reverse. This host-wide counter has no socket attribution and the monitored test connections remained clean. Both runner resource gates passed. The measured rates are from instrumented diagnostics. The earlier uninstrumented closest forward sample remains 39.347 Gbps with a 28.5 ms gap; the uninstrumented reverse sample at 41.347 Gbps was rejected with +92 OOB/missed and +92 test DATA retransmissions. See [the prior steady and TLS result](2026-12-07-r770-steady-tls-followup-result.md). The existing independent 8 GiB recovery receipt remains the recovery evidence.

Each table row below is the second scheduled 1 GiB range on one of the representative lanes, with 4,096 successful DATA reads. The table uses elapsed milliseconds and thread minor fault counts. Sender and receiver endpoints use the direction's fixed link addresses.

| Direction | Channel / range | Sender → receiver port / q | Range ms | DATA read ms | CRC ms | Inline write ms | Minor faults | Sender rwnd-limited increase |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Forward | 1 / 7 | 61351 → 23297 / q3 | 891.4 | 268.5 | 19.9 | 599.9 | 7,422 | 124 ms |
| Forward | 2 / 6 | 61352 → 26399 / q4 | 898.7 | 268.2 | 19.3 | 608.3 | 8,316 | 135 ms |
| Reverse | 1 / 8 | 61351 → 23237 / q3 | 791.9 | 357.0 | 19.5 | 412.6 | 9,895 | 42 ms |
| Reverse | 2 / 6 | 61352 → 26413 / q4 | 817.5 | 370.2 | 21.6 | 422.9 | 6,796 | 32 ms |

Per receiver, bucket timestamps use the monotonic clock. Cross-host alignment uses TCP tuples and sender cumulative acknowledged DATA bytes against the receiver range offsets, with framing overhead under 0.56 MB per 2 GiB lane. The forward sender's actual snapshot interval had a median near 50.6 ms. On q3 the minimum observed advertised window was 44,032 B, with 2,750,952 B not sent and 1,329,600,986 B acknowledged, near the end of the fourth 64 MiB bucket of the second range. Its write stage in that bucket was 33.4 ms. Later buckets took 39–46 ms to write, frequently at larger observed windows. On q4 the lowest sampled window was 261,120 B with 2,609,440 B not sent. Window-limited time identifies sender backpressure and cannot be added to receiver stage times or assigned to one write/fault interval from this watcher.

On the two selected queues, forward inline writes took 185–187 ms more per range and reads took 88–102 ms less. Reads, CRC and inline writes together cover over 99% of each forward range wall. All successful frame reads were at least 25 µs, a threshold that gives no per-frame blocked-time attribution here. The read timer covers header/payload and any wait or scheduling. The inline write timer includes mapping, copy, transaction accounting and any off-CPU time. Minor faults count per thread across each bucket. The run did not collect per-bucket hardware TLB events, mappings' PMD/PTE coverage, or the on-/off-CPU split inside writes. Fault counts changed in opposite directions between queues, which leaves page size, page tables and CPU wait unresolved. CPU cost for the full receiver was 0.696 s/GiB forward and 0.549 s/GiB reverse.

## Same-policy cold writer comparison

On R770-2 the same CPU set (16,18,20,22) and writer placement handled 2 GiB in four 512 MiB ranges, 256 KiB per call, 8,192 writes, with a pre-sized cold target on the experiment-owned private 3 GiB tmpfs. The mmap arm uses the mapped write helper; the pwrite arm uses `storage::writeAtAll`, also used by the existing independent transaction writer. Both fixture paths use the same content and fresh target on every trial. This experiment isolates write service; the V3 checkpoint, verification and resume path is outside the fixture.

| Pair | mmap wall ms | pwrite wall ms | mmap process CPU ms | pwrite process CPU ms |
| --- | ---: | ---: | ---: | ---: |
| A | 213.53 | 475.22 | 827.89 | 1857.72 |
| B (reversed order) | 209.41 | 473.23 | 832.93 | 1862.68 |
| C | 213.48 | 477.19 | 848.42 | 1887.78 |

Cold-write wall is the span through the final worker. File sizing cost was 0.045–0.058 ms; remount setup was captured separately in each `.mount` receipt. The median wall was 213.48 vs 475.22 ms, a pwrite penalty of 261.74 ms in the 2 GiB local sample. Every timed and separately traced arm passed the external SHA-256 against a Python-generated expected digest (`de7775825360375b2eceb05e9139ef422dd84906a50c03f0a59a2e8bfba4c69f`). Separate `shmem_add_to_page_cache` observations matched the exact target device and inode for both arms and each observed 1,024 order-9 folios, covering 2 GiB in 2 MiB folios. User-thread faults inside writes were 1,024–1,025 for mmap and 1–2 for pwrite, with zero major faults. The pwrite arm incurred the same allocation coverage in the kernel. A repeated local test under the same large-page policy therefore rules out pwrite as a candidate for recovering 30–65 ms. No V3 pwrite rollout or on-wire trial was justified.

## Reverse q3/q4 service and driver submission

Both hosts use mq with fq_codel leaves. For the reverse diagnostic, the R1 trace captured `napi_poll` on the dedicated interface and matched q3/q4 to their active IRQ CPUs. In heavy in-transfer 1 ms buckets (at least 128 units of NAPI work, boundary buckets excluded), q3's P99 maximum between polls was 566 µs and the longest observed was 1,190 µs. q4 was 452 µs and 1,497 µs respectively. q3 spent 17,309 of 34,031 polls at full budget and q4 15,724 of 39,825. Queue packet deltas and NAPI work counts agreed. These intervals include periods when no packet required service.

On R2, `net_dev_start_xmit` attributed submissions to the fixed test sender ports. P50/P95/P99 nonempty aggregate 100 µs bins were 525/722/848 kB, with a maximum of 1,044 kB. For q3 and q4 individually the P99 and maximum at this resolution were both about 261 kB per lane. These are driver-submission bytes including GSO effects. The timestamps on two independent hosts and this trace do not give wire packet spacing or ring occupancy. The exact test tuples had zero retransmission trace events and this reverse sample had zero R1 OOB/missed. The earlier +92 rejection identifies q3 DATA but lacks synchronized short-window TX and NAPI receipts. The observed gaps and burst sizes in a loss-free run do not establish which gap, backlog or burst caused the earlier loss. A lower per-socket ceiling was not justified by this comparison; it would need a loss-bearing observation and a matched throughput control under the same application cap.

## Reproduction and cleanup

- On R770-2, from `be39ed69f7f81229846dd313f4eb297cb3561ba1`, run the local comparator in a private mount namespace. Use a fresh evidence path matching the runner's pattern.

  ```bash
  cd /home/Su/projects/CPNetFlux
  out=/home/Su/experiments/CPNetFlux/2026-12-07-r770-8g-range-pwrite-01-local-insert
  mkdir -m 700 -- "$out"
  sudo -n unshare --mount --propagation private -- \
    bash tools/perf/run_r770_huge_writer_local.sh "$(readlink /proc/self/ns/mnt)" "$out"
  ```

  Final local results are in that directory. The preliminary runner failed its check by including its own output file in the digest input list, which was corrected. A first folio trace used a generic filemap hook that did not fire for tmpfs. Its evidence is retained in the earlier `-local` and `-local-folio` directories. The `-local-insert` rerun exited zero, with payload and mount removal confirmed.

- The fixed inter-node diagnostic used the following from the R770-1 project root, after both hosts built and passed binary receipt. Use a new run suffix with the same diagnostic selection for a new receipt only after reviewing runner-supported names and the isolation gate. The evidence below uses the supported ID of the actual run.

  ```bash
  CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tail-range-diag \
    python3 -B tools/perf/run_r770_cold_thp.py run 4fc00fd817c7ceb8894b7ae52d473dd492ca5d6c
  ```

  Evidence on both hosts is under `/home/Su/experiments/CPNetFlux/2026-12-07-r770-cold-thp-admission-01-tail-range-diag`. `matching-builds.json` records server `0080d1a7237668a69e27d6939f48714b88d10c3f2646eacba2f6b9cdf5220ba8`, download `1dc891a13ca919ef4e502ef9fb6c83133a2aef8498c048feecf0a1d3efffbb51` and upload `42463a49922fcc631f4e4698775db4db7af616f6a432d64edd4f33f34c5d545a`. `fwd-buckets.raw`, `rev-buckets.raw`, the socket watcher files, and `postflight.json` record raw timing and closure. The R1 `reverse-napi.bt` / `reverse-napi-rearm.log` and R2 `reverse-tx.bt` / `reverse-tx-rearm.log` under `/home/Su/experiments/CPNetFlux/2026-12-07-r770-8g-range-pwrite-01-net` retain the scoped traces and clock receipts. The rearmed traces cover the reverse transfer, and stderr was empty. Both hosts removed the experiment payloads and credentials and cleared experiment listeners. The existing production service was not restarted.

- Relevant CMake builds passed on both hosts. `ctest --test-dir build --output-on-failure -R 'PersistentMappedRangeTest|cpnetflux_mapped_.*smoke'` was 14/14 on R770-1, with the six selected mapped worker and benchmark cases 6/6 on R770-2. Python `py_compile` and Bash `-n` passed for the changed runners. `git diff --check` passed.

For the next forward experiment, the unresolved quantity is the elapsed share of inline write attributable to off-CPU scheduling, actual mapping page tables, and cold allocation/copy on the affected R770-2 lanes. Limit the next measurement to those same tuples and the second ranges and compare the two NIC-local receivers with equal page coverage. Advance a software candidate only if the measured mechanism can recover the 28.5 ms best-case forward gap and plausibly reach the usual 63–85 ms gap. For reverse, collect loss timing against q3/q4 services and the existing ceiling first, then evaluate one socket-only control if the two co-occur. Both directions still require the same 8 GiB integrity, recovery, resource and strict network acceptance, and at least 40 Gbps under the fixed application settings. Any device ring or persistent-storage conclusion requires a separate controlled measurement.
