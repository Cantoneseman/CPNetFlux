# R770 8 GiB target VMA, scheduling and checkpoint encoding results

Input `114ba53911a7c6359bb6632e032eed3c92b53c95`. Instrumented build `1f59d5ae31e71672cc3f7c8b7f3d393e559210da`. Paired build `c8a0efb795de394fdcf089832aeceda135c3fa3f`. See [the scope and fixed acceptance rules](2026-12-07-r770-8g-target-vma-01.md).

## Real target VMA and second-range diagnosis

Both samples used actual cold transaction files in experiment-owned `huge=within_size` tmpfs. The receiver matched the live mapping by virtual interval, file offset, device and inode before unmapping. q3/q4 were joined by the observed flow tuple, worker TID, range and monotonic time on the same host. Queue assignments followed the generated fixed flow plan. The four selected 1 GiB ranges each span 16 VMA windows.

| Direction / queue | Sender → receiver port | Channel / range / TID | Range wall ms | DATA read / inline-write ms | Mapped copy wall / CPU ms | Range / copy minor faults | Blocked / runnable ms |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |
| R1→R2 q3 | 61351 → 23297 | 1 / 8 / 324200 | 904.95 | 266.42 / 613.46 | 369.550 / 367.934 | 12,088 / 512 | 152.560 / 25.164 |
| R1→R2 q4 | 61352 → 26399 | 2 / 6 / 324202 | 895.19 | 254.79 / 616.29 | 369.909 / 368.360 | 6,211 / 513 | 163.982 / 18.707 |
| R2→R1 q3 | 61350 → 23241 | 1 / 8 / 993472 | 910.30 | 471.52 / 414.63 | 213.643 / 210.577 | 9,594 / 512 | 299.953 / 59.129 |
| R2→R1 q4 | 61352 → 26413 | 2 / 6 / 993474 | 803.81 | 371.30 / 408.82 | 211.508 / 209.262 | 11,333 / 512 | 196.428 / 45.122 |

- All 64 windows had 2 MiB-congruent virtual addresses and file offsets. Slots 2 and 12 of each selected range were sampled while still mapped. All eight 64 MiB samples had `ShmemPmdMapped=65,536 KiB` and `Rss=65,536 KiB`, with `N0=16,384` base-page units and `N1=0` on the NUMA node attached to the NIC. `KernelPageSize`, `MMUPageSize` and `numa_maps kernelpagesize_kB` reported 4 KiB as VMA metadata. `ShmemPmdMapped` supplies the actual resident PMD coverage for these snapshots. The sampled device and inode matched the actual transaction on each receiver.
- Each window had one observed first copy. The thread fault counter sampled around each window's copy calls reported 32 minor faults for 63 windows and 33 for one. The counter scope is a thread inside the copy timing interval. It does not contain fault addresses. The excess range faults occurred outside that interval. Selected ranges spent under 1 ms in map/unmap and 1.43–2.24 ms reading the bounded VMA snapshots. The evidence gives no reason to introduce an address alignment or memory-placement variant here.
- The scoped scheduler probe recorded 23,467 forward and 52,278 reverse descendant intervals. Selected ranges had zero unclassified clipped intervals. Runnable time is per worker across all stages, and ranges overlap in time. R2 spent 368 ms on-CPU in mapped copy while elapsed time was about 370 ms. Its roughly 158 ms higher copy CPU per GiB includes the first allocation/clear and copy together. The counter does not split those components. At most 19–25 ms of forward whole-range time on either measured lane was runnable delay. Inline-write, lock and scheduler counters are overlapping measurements.
- Forward q3 and q4 waited 149.659 and 170.005 ms for the common entry lock and held it 74.257 and 57.775 ms. Checkpoint wall for those ranges was 67.635 and 53.380 ms and manifest flush wall 67.171 and 44.433 ms. Across all eight ranges, 518 manifest saves encoded 84,957,846 bytes, taking 198.545 ms in serialization including 97.513 ms in record formatting. The two selected ranges had zero background checkpoint thread CPU. The checkpoint interval runs inside the existing certificate and checkpoint flow during the locked work. Summed formatter time identifies work to remove and cannot predict whole-task savings.
- The heavy diagnostic yielded 32.590 Gbps forward with a clean interface and no attributed retransmission. The reverse 32.143 Gbps sample was rejected by +335 R1 missed/OOB and +335 R2 DATA retransmissions. R2 port 61350 to R1 port 23241 (q3) had 90 and R2 port 61352 to R1 port 26413 (q4) had 245. The scheduler-launch path adds approximately 0.34–0.36 s before the timed client supervisor enters. Both diagnostic transfers passed V3 completion, 8,192 verified chunks, external SHA-256 and cleanup. The scope excludes these rates from formal acceptance.

## One candidate and local admission

Cache the encoded text for up to 8,192 chunk IDs per download session. A hit matches offset, length, checksum algorithm and value for that ID, and the serializer iterates current verified records only. Current offset ordering, coverage validation, text format, body CRC32C, atomic checkpoint publication and the 16-chunk cadence are shared with the control. The experiment requires explicit opt-in and an 8 GiB buffered-mmap download using 1 MiB CRC32C chunks. No new threads, locks or system parameters were used.

The isolated local comparison formats 512 growing manifests for eight interleaved ranges, adding 16 records per snapshot. Same R1 core, same input and build. A separate complete series compared all 512 encodings byte by byte. The measured samples each produced 83,522,240 bytes. They include record insertion and serialization with a cold cache on each new series. They do not model simultaneous workers or atomic temp file I/O.

| Local pair | Control wall / CPU ms | Candidate wall / CPU ms | Wall saved ms |
| --- | ---: | ---: | ---: |
| 1 | 140.549 / 140.509 | 78.994 / 78.974 | 61.555 |
| 2, candidate first | 127.408 / 127.348 | 74.642 / 74.642 | 52.766 |
| 3 | 126.877 / 126.849 | 74.946 / 74.926 | 51.932 |

The median saving of 52.766 ms passed the predeclared 28.5 ms local gate. The regression test also compared against the pre-optimization stream serializer after deleting, replacing and changing checksum records and around the capacity boundary.

## Formal bidirectional 8 GiB A/B

Four unciphered TCP DATA lanes, fixed RSS q2–q5, receiver cores R1 8,9,10,11 and R2 16,18,20,22, and explicit binds 192.168.100.1/2. Both arms use a fresh private tmpfs target with `huge=within_size`, 1024/1024 RX/TX rings, 256 KiB DATA frames, 1 MiB SO_RCVBUF request, 1.5 GB/s application cap per lane, 2 GB/s socket ceiling, no compression, CRC32C and a checkpoint every 16 1 MiB chunks. The target is 68,719,476,736 bits in at most 1.717987 seconds on the timed task, including necessary receiver setup. Detailed timing and BPF are off for this matrix. Adjacent A/B and B/A pairs were fixed before testing.

| Direction | Run | Checkpoint cache | Timed seconds | Task Gbps | Network and correctness |
| --- | ---: | --- | ---: | ---: | --- |
| R1→R2 | 01 | Off | 1.779402 | 38.619 | Pass |
| R1→R2 | 02 | On  | 1.715529 | 40.057 | Pass |
| R1→R2 | 03 | On  | 1.700582 | 40.409 | Pass |
| R1→R2 | 04 | Off | 1.762666 | 38.986 | Pass |
| R2→R1 | 01 | Off | 1.711999 | 40.140 | Pass |
| R2→R1 | 02 | On  | 1.657577 | 41.458 | Pass |
| R2→R1 | 03 | On  | 1.713325 | 40.109 | Pass |
| R2→R1 | 04 | Off | 1.709612 | 40.196 | Rejected by the receive and socket gates |

Forward pair savings were 63.873 and 62.084 ms. The two forward arm medians were 38.803 and 40.233 Gbps. The first reverse pair saved 54.422 ms. The later reverse pair has no valid performance contrast because the control failed. That control had +374 RX missed and +374 RX out-of-buffer on R1. The matching reverse DATA socket, `192.168.100.2:61350 → 192.168.100.1:20081` on q2, had 374 retransmissions and 541,552 retransmitted bytes. The other three DATA sockets had zero retransmissions. Receive queue and socket deltas are linked to the measured transfer. The single occurrence does not establish a causal effect of caching on network loss.

All eight completed 8,589,934,592 bytes, 8,192 verified chunks, independent SHA-256 `9e512a27872c981ec96a12dc2fa59065ce2a1850ecb2a4580b992c116847412a` and resource and cleanup checks. All had four observed DATA flows on q2–q5. Seven rows had clean interface and attributed-socket gates. The final postflight shows both payloads and temporary credentials removed, private mounts cleaned, scoped listeners gone and the prior listener identity preserved. All four candidate rows cleared 40 Gbps, with the closest approximately 2.46 ms below the 40 Gbps wall-time limit. The strict matrix failed (`stage_pass=false`) because a clean control was required for every pair. No failed row was retried or replaced. Keep the candidate opt-in. The prior 5 GiB, TLS and independent 8 GiB recovery receipts retain their own acceptance scope.

## Recovery, builds and evidence

A local two-process recovery exercise on an owned R1 tmpfs fixture used the cache and the real `DownloadSession`/manifest store. The first process wrote 20 chunks and exited before flushing the last four. The resumed process read exactly 16 published records, enabled and warmed the cache, pruned one deliberately corrupted chunk through CRC32C, rewrote missing ranges and reopened the committed manifest with 32 verified chunks. The fixture was removed. This exercise covers the modified checkpoint path locally.

Both servers built the same `c8a0efb795de394fdcf089832aeceda135c3fa3f` CMake Ninja RelWithDebInfo configuration. The paired run's `matching-builds.json` records the following identical SHA-256 values.

| Binary | SHA-256 |
| --- | --- |
| `cpnetflux-gridftp-server` | `c2ce9482e33d6880545eccf3e29cd077ffd703288aa31ca06277418a4d88977c` |
| `cpnetflux-tree-download-client` | `6eda8b42f3cf1be0292ef0114c141875d9263a24e880ed3b00dd2a5553fd7709` |
| `cpnetflux-tree-upload-client` | `0bf7c3b4bc9e2916c34f9911ed00c7efc399c17eb6ee065afec77d8567d0ce1e` |

The instrumented build passed 25/25 selected CTests on both hosts. The paired build passed 42/42 on both. Bash syntax, Python compilation and Git whitespace checks passed. Reproduction from R1 in the project root uses the matching Git revision on R2 and a fresh, isolated data-network window.

```sh
ctest --test-dir build -R 'MappedFileWindow|PersistentMappedRangeTest|cpnetflux_mapped_.*smoke' --output-on-failure
ctest --test-dir build -R 'DownloadManifest|DownloadSession|ManifestSerializationWorkTest|PersistentMappedRangeTest|cpnetflux_mapped_.*smoke' --output-on-failure

CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tail-target-vma-diag \
  python3 -B tools/perf/run_r770_cold_thp.py run 1f59d5ae31e71672cc3f7c8b7f3d393e559210da
CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tail-checkpoint-encoding \
  python3 -B tools/perf/run_r770_cold_thp.py run c8a0efb795de394fdcf089832aeceda135c3fa3f
```

Use new evidence names for any further experiment and leave these directories intact. The original copies are under `/home/Su/experiments/CPNetFlux/`. For diagnosis, use `2026-12-07-r770-cold-thp-admission-01-tail-target-vma-diag/`, the raw client and BPF logs on the respective receivers, and `r1-q3-q4-joined.txt`, `r2-q3-q4-joined.txt` and `join-receiver-observations.py` on R1. For the matched matrix, use `2026-12-07-r770-cold-thp-admission-01-tail-checkpoint-encoding/`, in particular `matching-builds.json`, `postflight.json`, `isolation.json`, the eight task and acceptance JSON pairs, and per-socket event logs. For the local checks, use `2026-12-07-r770-8g-checkpoint-encoding-local/`, with `bench.cpp`, `series.txt`, `recovery.cpp` and `recovery.txt` on R1.

The remaining 8 GiB acceptance dependency is a full reverse A/B in a separately established, clean RX window with the same four-flow load and ring settings. The current record gives a q2 DATA tuple and loss counts to compare with the earlier q3/q4 events. Do not select samples from either direction to close that dependency. The evidence scope is R770 cleartext V3 TCP with private tmpfs. Physical storage, site WAN and production deployment require their own acceptance.
