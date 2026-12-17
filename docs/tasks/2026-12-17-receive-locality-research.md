# Receive locality recovery attribution

## Scope

Add per-range counters for receive handoff locality mismatches and the current three-miss stop. Do not change the scheduling decision. Rebuild the same committed version on R770-1 and R770-2, then run six 16 GiB R1-to-R2 transfers with the existing automatic and page-preparation modes. Use the metrics to test whether cross-node execution and the stop condition repeat in a slow run.

## Non-goals

- Do not change receive worker affinity, CPU sets, NIC queues, RSS/RPS/RFS, TCP settings, mounts, THP, memory policy, page preparation limits, or the handoff threshold.
- Do not promote a mode or claim that CPU node locality caused the throughput change.
- Do not treat diagnostic throughput as a production baseline.

## Acceptance

1. Report each range's preferred node, mismatch sample count, whether locality correction stopped, handoff count, receive bytes attributed to each CPU node, and thread faults.
2. CMake build and focused ReceiveLocality|MappedFileWindowTest CTest pass on both hosts.
3. R1 and R2 use one pushed commit, matching build configuration and matching executable SHA-256 before network runs.
4. Run three interleaved pairs of 16 GiB V3 TCP downloads, eight connections, ordinary /dev/shm, explicit 192.168.100.1/192.168.100.2 binds, CRC32C, compression off, full independent SHA-256, and network/queue/drop/retransmission evidence. Do not change network configuration.
5. Preserve every run and state what the counters can and cannot establish.

## Affected project files

- include/cpnetflux/core/io/receive_handoff.h
- include/cpnetflux/core/io/persistent_tree_transfer.h
- src/core/io/persistent_tree_transfer.cpp
- 	ests/unit/mapped_file_window_test.cpp
- docs/tasks/2026-12-17-receive-locality-research.md

## Research basis

The Linux networking guide describes RFS as steering packet processing toward the CPU that consumes the socket data. Linux NUMA documentation describes page placement as dependent on task location and notes that automatic migration has its own sampling and fault costs. NUMA scheduling research motivates keeping work near its data. These sources support testing locality as a separate variable. They do not establish that it caused CPNetFlux's observed slow run.

- Linux kernel, [Scaling in the Linux Networking Stack](https://www.kernel.org/doc/html/latest/networking/scaling.html)
- Linux kernel, [Automatic NUMA balancing documentation](https://docs.kernel.org/admin-guide/sysctl/kernel.html#numa-balancing)
- Goglin and Furmento, [Memory Migration on Next-Touch](https://www.kernel.org/doc/ols/2009/ols2009-pages-101-110.pdf)
- Acar et al., [The Data Locality of Work Stealing](https://www.cs.cmu.edu/~guyb/papers/locality2000.pdf)
