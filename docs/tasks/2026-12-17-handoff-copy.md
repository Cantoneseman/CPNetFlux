# CPNetFlux handoff copy control

Date 2026-12-17
Input commit 8c975a51a9a9ad8b8626e686307ce35ab9e96d2f

## Scope

Add an explicit handoff_copy experiment that retains the same HandoffPool, candidate count, frame-boundary ownership, range layout, CRC32C and publication as handoff readv. Receive each frame into its reusable buffer and copy verified data to the final mapped file on the owning worker. Test whether the destination first-touch context changes total cost when scheduling is held constant.

## Non-goals

No default promotion, network or CPU affinity changes, THP or mount changes, new storage format, kernel changes, extra writer thread, protocol changes or reduced integrity. Do not claim that user-mode faults are faster before measurement. Do not combine this experiment with page preparation.

## Acceptance

Exercise mode selection and distinct byte accounting, mmap failure, resume exclusion, unaligned tails, multiple mapped windows, frame-boundary yields and independent SHA-256 through the existing automatic-download test. Run relevant CMake and CTest gates on both hosts at a fixed commit. Compare both modes in interleaved 16 GiB ordinary end-to-end downloads, with CPU, faults, retransmission and receive-buffer counters retained. Keep setup, copy, CRC and publication inside the timed process. A negative result keeps current defaults and closes this hypothesis.

## Affected files

- include/cpnetflux/config/tmpfs_receive_mode.h
- include/cpnetflux/core/io/persistent_tree_transfer.h
- src/apps/download_cli.cpp
- src/core/io/persistent_tree_transfer.cpp
- src/core/io/tree_transfer_client.cpp
- tests/unit/mapped_file_window_test.cpp
- tools/test/run_cpnetflux_automatic_download.py
- docs/tasks/2026-12-17-handoff-copy.md

## Evidence

Prior post-handoff cycles samples from two 16 GiB forward runs total 35,605. Exclusive classification is fault/shmem 69.52%, copy 19.98%, network 3.47%, IRQ 1.73%, unmap 1.94%, remaining 3.36%. These are sampled receiver-process cycles with instrumentation, not whole-host or wall-clock shares. The older copy experiment predates HandoffPool. New measurements must compare matching scheduling rather than combine historical throughput figures.

Raw evidence will remain under /home/Su/experiments/CPNetFlux/2026-12-17-handoff-copy.

## R1 implementation gate

The old binary rejected handoff_copy before implementation. The experiment now records handoff_copy_bytes separately from handoff_readv_bytes and buffered_tmpfs_bytes. Handoff copies yield only after successful mapped writes and frame certification. Page-preparation combinations are rejected. The default selector is unchanged.

R1 built the affected executables and unit tests. The focused CTest selection passed 78/78, including automatic-download failure, recovery, content checks and the new mode. Logs are retained under the experiment evidence directory.

## Local allocation control scope

The ordinary handoff-copy comparison did not reproduce a stable gain. Add a standalone local 16 GiB mechanism probe under docs/experiments/2026-12-17-handoff-copy. Retain eight lanes, 256 KiB copies, the existing 24-candidate HandoffPool and 4 MiB observation interval. Compare first write to a sparse ordinary tmpfs file, overwrite with the same mapping, and overwrite after unmapping and remapping the resident file. Every pass changes all bytes and verifies the entire file by pread after timing.

This diagnostic has no network, CRC, protocol or publication, maps each lane's complete range instead of runtime 64 MiB windows, and reuses allocated pages only in the explicitly warm controls. Its rates cannot be reported as CP throughput or a strict CP ceiling. File creation, mapping, pool startup and verification are recorded separately. No preallocation, memory-policy or system changes are permitted.

Acceptance requires a small all-pass smoke with full content verification, strict compiler warnings, matching source/header/binary identities on both hosts before their local tests, three 16 GiB repetitions per host, complete cleanup and unchanged sampled network/mount state. Preserve all results including unfavorable ones. Affected files additionally include this task and the compact experiment source, runner, analysis, receipts and report. Raw payloads and executables remain outside Git.

## Completed result

Runtime commit b7049716a2b2fd476232123c943f6421cb609d6b was pushed and read back from GitHub, then synchronized to R2. Both hosts built matching binaries and passed 78/78 focused CTest cases before transfers. Twenty-four 16 GiB transfers passed independent SHA-256. The ordinary forward confirmation gave only +0.14% median paired change, and reverse measurements included regression and higher OOB/retransmission. Keep handoff_copy explicit and keep defaults unchanged.

The separately committed local probe 7f6140e2b1e56d8e580b5109efc6d0c6908e21a7 was pushed and read back, then built identically on R2. Two 64 MiB smoke runs and eighteen 16 GiB passes verified all contents. R2 first write was 59.37 Gbps versus 98.44 Gbps after remapping allocated pages, both with about 4.19 million minor faults. These local write rates exclude setup, remap, verification, network, CRC and publication. They are mechanism diagnostics, not CP throughput or a hard ceiling.

Compact receipts and reproducible analysis are in docs/experiments/2026-12-17-handoff-copy/README.md. Raw output is under the original experiment directory. Three harness recoveries, including the duplicated-hostname route-query issue in the local-only probe, are documented there. The route selector now uses the interface address and has both address cases tested. No system configuration was changed.

The next implementation needs a mechanism that lowers total fresh-file allocation cost or overlaps it without reproducing the failed preparation/copy paths. Existing defaults, CRC, publication and recovery remain intact. No verified 100 Gbps file-path design is claimed. There are no running experiment processes or remaining payloads from this stage.
