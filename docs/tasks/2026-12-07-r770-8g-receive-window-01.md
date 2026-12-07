# R770 8 GiB 明文接收窗口对照

输入提交 15cb89f75d3c3e622d90adc6efcc0b5c0448d6b7。工作范围仅含双向 8 GiB V3 TCP 完整任务。既有 5 GiB、四流 TLS、8 GiB 恢复及现场收据继续保留。

R1 的 NIC 本地 NUMA 只有一个 72 MiB LLC。R2 有两个 72 MiB LLC，分别位于两个 socket/NUMA，NIC 本地 node 0 的所有 CPU 共用同一 LLC。无法在本地 NUMA 内做跨 LLC 对照。维持现有四个 NIC 本地独立物理核、RSS q2–q5 和 IRQ/SMT 避让。

两份既有窗口收据显示，固定取每条 DATA 流 ACK 32 MiB 至 2.14 GB 之间的 10–11 个 ESTABLISHED 采样点。前向两份样本共 82/88 点存在待发积压，反向为 69/84。前向每条流采样覆盖区间内窗口受限累计增加 98–162 ms，反向 22–46 ms。前向窗口低至 43 KiB，常见 RTT 170–235 µs，同时有待发数据。用在途估计 unacked × snd_mss，加 64 KiB 余量标记窗口余量偏低，前向 6/88、反向 2/84，前向前后采样间 sndbuf_limited 均为零。与 R2 较高的 mapped-copy CPU 一并解释为接收窗口回压假说。采样间隔约百毫秒，不能将累计受限量当作可追回时间，也不能区分窗口补充延迟与短暂写入空档。

候选只在新明文 A/B 的接收进程显式申请 2 MiB SO_RCVBUF。旧臂申请 1 MiB。两端 rmem_max 读值均为 4 MiB，预期数据 socket 实际回读分别为 4 MiB、2 MiB。逐 lane 证据必须吻合。最多四流，2 MiB 路径限明文 TCP。保持原 phase、socket 出队平滑、1024/1024 ring、256 KiB DATA、每流 1.5 GB/s、CRC32C、1 MiB chunk、每 16 块 checkpoint、冷事务目标和同口径整任务计时。反向历史丢包集中约 92 次重传到一条 DATA socket；接收窗口试验同时检查反向丢包，不能把缓冲变化等同于 NIC 队列修复。

受影响文件为 framed_data_socket.cpp、persistent_tree_transfer.cpp、persistent_data_session_test.cpp、年度 runner 的公用 V3 校验及 headroom/cold-thp runner、私有挂载入口、本任务及结果。生产服务、TLS、内存或内核全局策略、帧协议、既往未跟踪文件不在范围内。无其他候选扫描。

两端同固定提交及同构建后各方向按 1、2、2、1 MiB 采集两对 8 GiB，使用 runner 原隔离、SHA、8192 块、进程、资源、socket 及 NIC 零错误门。保留所有完成的拒收样本；完整性、配置或清理失败时停止。每方向两份候选均达 40 Gbps 且零错误才算绝对稳态通过。因果收益采用同方向匹配且均合格的配对及窗口计数，少于两对仅报告可比较的观测。候选未过门时不改变默认配置。
