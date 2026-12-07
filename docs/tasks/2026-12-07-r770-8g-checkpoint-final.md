# R770 8 GiB checkpoint cache final reverse acceptance

Base report and code tree: 2e3ae350578333847e38c48721784c142d349c12. Paired runtime: c8a0efb795de394fdcf089832aeceda135c3fa3f. Retain the original eight rows and their failed aggregate gate. Reference both clean forward pairs only for the forward result.

## Fixed reverse run design

- Primary run ID: 2026-12-07-r770-cold-thp-admission-01-tail-checkpoint-reverse. Send only R2→R1. The order is A/B then B/A. A is cache off; B is the same explicit cache opt-in used previously. The legacy runner labels A startup and B cache. Run all four rows including any row after a network rejection, subject to environment, ownership and cleanup safety.
- The same runtime SHA, fixed RSS q2–q5, R1 receiver cores 8–11, data binds 192.168.100.2→192.168.100.1, fresh private huge=within_size tmpfs targets, 1024/1024 rings, four V3 DATA TCP lanes, 256 KiB frames, 1 MiB SO_RCVBUF request, 1.5 GB/s per lane application pacing, 2 GB/s per-socket ceiling, CRC32C, 1 MiB chunks, checkpoint every 16 chunks, and no compression. Use the existing light queue and socket counters. The formal timer includes the target setup and excludes external SHA.
- All four must pass the original strict network, application, SHA-256, 8,192 verified chunk, resource and cleanup gates. Both B rows must meet or exceed 40 Gbps. A can land below 40 Gbps. Preserve both comparisons, including negative savings, with no pooling of controls from different windows.
- If both B rows pass and a control is rejected by a network event, permit exactly one whole AB/BA in a new empty window, run ID 2026-12-07-r770-cold-thp-admission-01-tail-checkpoint-reverse-retry. Keep both aggregate receipts. The retry does not replace individual rows in either existing window. Other failures imply separate diagnosis, not an automatic retry.
- Register the two reverse IDs in the existing cold-tmpfs runner, allowlists and size map. No change to the original run ID or C++ binaries, and no global networking, ring, IRQ, RSS, NUMA, THP or service changes. R1 is the only repository writer. R2 builds published revisions. Candidate remains disabled by default; prior 5 GiB and TLS scopes stay separate.

## Recovery and field boundary

Previous 8 GiB inter-host recovery and local cache-on manifest interrupt/rewrite evidence remain separate. If a fresh cache-on 8 GiB interruption is needed for the exact candidate, use an owned independent correctness run, its own directories and scope, with the same frozen runtime, final independent SHA and cleanup. Keep it out of formal timing.

Affected files: the plan and results, tools/perf/run_r770_cold_thp.py, tools/perf/run_r770_large_file_headroom.py, tools/perf/run_r770_cold_thp_receiver.sh, tools/perf/r770_annual_optimized_node.py, and the current field acceptance guide for scoped compatibility notes. Record the measured 45–50 Gbps boundary and the separate WAN/durable-storage and Starlight deployment dependencies. No site deployment is in this run.
