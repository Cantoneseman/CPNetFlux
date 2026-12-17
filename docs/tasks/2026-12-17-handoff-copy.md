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
