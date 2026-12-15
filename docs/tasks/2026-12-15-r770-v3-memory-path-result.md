# 2026-12-15 R770 V3 memory data-plane result

## Inputs and fixed revision

- Source revision: 10e38f95e061872d5d67e78b39851863e0a74393
- R770-1 and R770-2 built the same source revision.
- R770-1 benchmark SHA-256: db63a299e51bb54fe4b0a6cc55d5104113de76fc10351e4f8e45a212e2fde1ee
- R770-2 benchmark SHA-256: db63a299e51bb54fe4b0a6cc55d5104113de76fc10351e4f8e45a212e2fde1ee
- The cross-host evidence is under /home/Su/experiments/CPNetFlux/2026-12-15-v3-memory.

The transfer data plane used plain V3 TCP with explicit local addresses 192.168.100.1 and 192.168.100.2. The runner made no network changes. It did not set MTU, ring size, queue count, RSS, TCP sysctls, CPU affinity, pacing, or application rate limits.

## What changed

PersistentMemorySource lets the V3 sender read immutable bytes directly from an owned memory span. The sender skips source open, fstat, file advice, and file read staging for this diagnostic path. It still sends the normal V3 range, work lease, DATA CRC32C, range end and directory end protocol.

The benchmark has four paths.

- mm uses an anonymous source and a receiver anonymous buffer that is zero touched before the transfer.
- cold uses an anonymous source and a receiver anonymous buffer whose pages are first touched during the transfer.
- mf uses an anonymous source and publishes a tmpfs receiver file.
- ff uses a tmpfs source and publishes a tmpfs receiver file.

Both memory receiver paths verify DATA CRC32C and range coverage directly into the target span. File receiver paths use the existing automatic V3 tmpfs direct receive path. Each result is independently checked with SHA-256.

## 8 GiB, 8 lane matrix

Values are sender side transfer Gbps. Each row is one or two runs from the cross-host evidence.

| Mode | R770-1 to R770-2 | R770-2 to R770-1 | Main receiver cost |
|---|---:|---:|---|
| mm | 81.95, 76.20 | 91.13, 83.56 | memory target |
| cold | 52.69 | 91.13 | first touch page faults |
| mf | 23.96, 25.37 | 54.85, 55.70 | tmpfs file publish |
| ff | 21.98, 25.21 | 58.48, 57.03 | tmpfs file publish |

All 8 GiB cases transferred 16 ranges, had matching SHA-256 b32ad1af86be84aa97503b9d080e28e78697f99bc6e0a445bddc3910e7a8c31c, and completed with CRC32C. The raw JSON also contains per-connection retransmissions, congestion window, MSS, RTT, delivery rate, send-buffer limited time and send window.

A 2 GiB lane sweep is in lane-sweep-diagnostics-2g/results.jsonl. The stable shape is monotonic memory scaling from one to eight lanes, while file output stays bounded by the receiving file path. On R770-1 to R770-2, memory reached 29.37, 37.73, 48.35 and 64.20 Gbps for 1, 2, 4 and 8 lanes in this short sweep. The same modes reached 9.52, 16.24, 21.31 and 21.40 Gbps for tmpfs output. The reverse direction reached 25.53, 53.93, 64.46 and 78.19 Gbps for memory and 14.78, 24.42, 35.80 and 53.15 Gbps for tmpfs output.

## Interpretation

The sender-side memory path is no longer the dominant software cost. It reaches roughly 80 to 90 Gbps and approaches the earlier raw TCP reference near 94 Gbps, with V3 framing and CRC32C still present.

The production file path remains limited by receiver-side tmpfs handling. In the slow direction, the receiver accumulated about 2.1 million minor faults for an 8 GiB file and consumed much more CPU than the sender. The slow direction also showed high TCP receive-window limited time. This points to page allocation, mapped file writes, checksum/state certification and publication work in the receiver path. Additional TCP lanes alone cannot remove that cost.

The result is a diagnostic boundary. It proves the V3 protocol and memory transport can use most of the link. It does not claim that CPNetFlux file transfer already reaches 100 Gbps.

## Acceptance and remaining work

- The R770 loopback smoke passed for mm, cold, mf, ff, mode mismatch rejection and a one-lane case.
- Both R770 hosts built the same source revision and benchmark SHA-256.
- The cross-host matrix passed both directions, all SHA checks and before/after network snapshots. Snapshot differences contain only timestamps and the expected route line for the local host.
- Related build targets passed. The focused CTest command for the new smoke passed.

The next implementation stage should isolate receiver file work. Candidate measurements are pre-touching tmpfs pages before the timed interval, changing the mapped write window size, and comparing direct mapped receive with bounded pwrite while keeping the network baseline fixed. A candidate should be accepted only if it improves the file path in both directions and preserves SHA, range coverage, publication and retransmission evidence.
