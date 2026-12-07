# R770 final 8 GiB checkpoint-cache acceptance

[Registered plan](2026-12-07-r770-8g-checkpoint-final.md) and [original matrix](2026-12-07-r770-8g-target-vma-01-result.md). The explicitly enabled checkpoint encoding cache passes the 8 GiB, 40 Gbps candidate threshold in both directions across the retained clean forward pairs and the independent complete reverse window. Cache remains off by default. This result covers four-flow V3 TCP on the two R770 hosts with private huge=within_size tmpfs, and includes necessary receiver setup in task time. The external SHA-256 readback is measured separately.

## Final matched evidence

The independent reverse window used A/B then B/A, where A disables the cache and B enables it. Both endpoints bound their 192.168.100.1/2 data addresses. They used 1024/1024 RX/TX rings, q2–q5, R1 receiver CPU cores 8–11, four DATA TCP lanes, 1.5 GB/s application pacing per lane, a 2 GB/s socket ceiling, 256 KiB DATA, a 1 MiB SO_RCVBUF request, CRC32C with 1 MiB chunks, a 16-chunk checkpoint interval, and no compression.

| Order | Arm | Task seconds | Task Gbps | R1 q2 DATA socket | q2 packets | Network and correctness |
| ---: | --- | ---: | ---: | --- | ---: | --- |
| 1 | A | 1.668512 | 41.186 | R2:61350 → R1:20039 | 1,485,121 | Pass |
| 2 | B | 1.685616 | 40.768 | R2:61350 → R1:20059 | 1,484,656 | Pass |
| 3 | B | 1.682370 | 40.847 | R2:61350 → R1:20077 | 1,487,127 | Pass |
| 4 | A | 1.743400 | 39.417 | R2:61350 → R1:20081 | 1,487,011 | Pass |

Both B rows cleared 40 Gbps. The B median was 40.807 Gbps and the A median was 40.302 Gbps. In adjacent pairs B took 17.105 ms longer and saved 61.030 ms respectively. The reverse comparison provides mixed evidence of a cache-specific speedup. The previously accepted forward B rows measured 40.057 and 40.409 Gbps and saved 63.873 and 62.084 ms respectively over their adjacent A rows. The original reverse rejection and aggregate failure remain in the original receipt. That rejected q2 control showed 374 RX missed, 374 OOB and 374 retransmits. In the new window all four tasks had zero NIC errors, RX missed/OOB and attributable TCP retransmissions on either endpoint, including q2 in every task. These are counter and terminal socket observations. The cause of the earlier q2 loss remains open.

Each new task verified 8,192 chunks, 8,589,934,592 bytes and SHA-256 9e512a27872c981ec96a12dc2fa59065ce2a1850ecb2a4580b992c116847412a. Preflight verified a bounded idle window, and the final postflight reports stage_pass=true, no launch error and verified cleanup of both hosts. This complete independent reverse window closed both pairs and the reserved retry was unused.

## Independent cache-on interruption and resume

A separate R2→R1 run on ordinary tmpfs reused the fixed RSS plan and plain four-lane buffered mmap download. Both client invocations requested the cache. The driver stopped only the experiment client after 16 verified chunks were published, confirmed exit -15, saved the uncommitted checkpoint and verified absence of a success summary. Restarting the same target with --resume skipped 16,777,216 verified bytes, transferred 8,573,157,376 bytes and reported V3/TCP success over four DATA connections. Readback confirmed the full byte count, 8,192 verified CRC32C chunks and the same independent SHA. Both hosts recorded zero NIC violations, zero host TCP retransmit increments and zero swapouts. Both removed temporary payloads and credentials and closed scoped listeners with identity unchanged. Recovery is a correctness result outside the throughput matrix.

## Limits and field validation

- The 8 GiB budgets at 45 and 50 Gbps are 1.5271 and 1.3744 seconds. The fastest B in the accepted forward comparisons needs another 173.48 ms for 45 Gbps; the fastest B in the independent reverse window needs another 155.27 ms. Four application lanes at 1.5 GB/s allow 48 Gbps or approximately 1.4317 seconds for 8 GiB before protocol, setup or tail costs. 50 Gbps requires a larger application payload allowance.
- The [previous raw TCP and steady TLS evidence](2026-12-07-r770-steady-tls-followup-result.md) measured 47.995 Gbps for 0.300 seconds without loss. About 1/8 seconds near 48 Gbps produced RX missed/OOB increments of 147/575 forward and 323/11,068 reverse. The first dependency for stable 45 Gbps is a longer clean raw window with per-queue and per-socket evidence before increasing the application allowance. The checkpoint result does not explain the onset of network loss.
- The 5 GiB clear-text formal medians remain 40.21 and 40.30 Gbps, and the separate V3 token plus control/DATA TLS runs still have three clean results above 30 Gbps in each direction. The 8 GiB cache flag applies only to an opted-in, 8 GiB, 1 MiB CRC32C mmap download. Existing 5 GiB and TLS evidence retains its original configuration.
- The [100G field guide](../release/100G_FIELD_ACCEPTANCE.md) uses pwrite plus file and directory fsync for the real storage route. The five shell blocks passed bash -n. The pinned server and download binaries advertise the guide's 20 server and 34 download flags, including bind, link cap, DATA frame, resume, CRC and TLS controls. The current sources accept the layered TLS pacing value and durable commit policy. The real command combination still needs target-site validation with actual endpoints, WAN counters, certs, storage and capacity. For Guangzhou, R770 paired-site four-lane mTLS upload/download covers the managed CLI, while the real Starlight gateway, trusted identity mapping, authorized mounts, certificates and cross-site authorization still require site verification. See [managed-site evidence](2026-12-07-r770-tx-burst-diagnosis-result.md) and [deployment runbook](../release/STARLIGHT_RUNBOOK.md).

## Reproduction and receipts

The original matrix runtime commit was c8a0efb795de394fdcf089832aeceda135c3fa3f. The independent reverse and recovery registrations were dd4d87df47f6a2605db32fb2cf97bcbcd815d812 and d19b9fe714dc3cb9490c6bbdef91cd6119d3396e respectively. All three runtime binary digests are identical at each measured revision on both hosts. The results-only publication uses the same build and hashes.

| Target | SHA-256 |
| --- | --- |
| cpnetflux-gridftp-server | c2ce9482e33d6880545eccf3e29cd077ffd703288aa31ca06277418a4d88977c |
| cpnetflux-tree-download-client | 6eda8b42f3cf1be0292ef0114c141875d9263a24e880ed3b00dd2a5553fd7709 |
| cpnetflux-tree-upload-client | 0bf7c3b4bc9e2916c34f9911ed00c7efc399c17eb6ee065afec77d8567d0ce1e |

Build with cmake --build build --parallel 4 --target cpnetflux-gridftp-server cpnetflux-tree-download-client cpnetflux-tree-upload-client. Dual-host CTest passed 42/42 using the filter DownloadManifest|DownloadSession|ManifestSerializationWorkTest|PersistentMappedRangeTest|cpnetflux_mapped_.*smoke. The modified Python files and recovery driver passed py_compile, the receiving launcher passed bash -n, and the tracked runner changes passed git diff --check. The Python runner gates covered the original, reverse and reserved retry orders.

Commands used from the R1 project root at the registered revisions. The run IDs are single-use identifiers. Use newly registered IDs and an empty isolated window for a new experiment.

~~~bash
CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tail-checkpoint-reverse \
    python3 -B tools/perf/run_r770_cold_thp.py run dd4d87df47f6a2605db32fb2cf97bcbcd815d812

PYTHONPATH="$PWD/tools/perf" \
    CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tail-checkpoint-recovery \
    python3 -B /home/Su/experiments/CPNetFlux/2026-12-07-r770-8g-checkpoint-final-tools/recovery.py \
    d19b9fe714dc3cb9490c6bbdef91cd6119d3396e
~~~

Under /home/Su/experiments/CPNetFlux/ on the R770 hosts, the fixed evidence directories have prefix 2026-12-07-r770-cold-thp-admission-01-tail-checkpoint- and end in encoding, reverse and recovery. The reverse postflight.json, isolation.json, matching-builds.json, four sample receipts and socket events preserve timestamps and exact counters. The recovery-result.json, partial.manifest, interrupt.log, resume.log, recovery-network.json and recovery-cleanup.json preserve the correctness exercise and teardown.
