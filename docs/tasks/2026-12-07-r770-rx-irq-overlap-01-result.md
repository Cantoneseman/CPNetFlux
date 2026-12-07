# R770 同 NUMA 接收进程和活跃 RX IRQ 共核对照结果

## 判定

5 GiB 前向 V3 的独立准入样本为 **34.488 Gbps / 1.245348 s**。该样本通过 V3 终态、文件树、独立 SHA、5,120 个 checkpoint、资源和网络门。距 35 Gbps 尚需缩短 **18.2 ms**，距 40 Gbps 尚需缩短 **171.6 ms**。同轮共核臂有四次重传。准入未达标，双向五对、长任务和安全路径仍待验收。

两对详细剖析固定 DATA RSS，避开目标流的 RX IRQ 物理核后，前向整任务分别缩短 11.33% 和 11.49%。映射写 CPU 与墙钟下降，逐 lane 的 payload 读等待反而增加。预注册的「降低慢 lane 的 payload 等待」判据没有通过。结果支持进程放置能降低写入开销，尚无法将全部收益归给 RX IRQ 竞争。R2 的本机短测表明，提前写入算入成本后，保留映射和重建映射的两条预写路线都高于直接首写。现有资料仍没有可放行的结构性写入候选。

## 实验边界

输入 `2a5c7639330a1a962fcf00157881355746ccccd9`。R1 提交并推送 `d20a55b0039cf9169ec4e4e8f90e300329e6eb9f`，R2 快进构建后执行原轮。`9080d340bdc30c620b21378b61ea9698c886093e` 修复观察器对 procfs 退出竞态的处理并增加本机映射重访测试。两个固定版本的三个运行时程序 SHA-256 一致。`cpnetflux-mapped-cost-bench` 新版双端 SHA-256 为 `8a748fd6508a29299b4d126e7b1048143b4fc873e550fd3e5f9ed2d93baf83ce`。

两臂同配置使用 `eno17095np0` 和 `192.168.100.1/2` 直连、四流 V3 TCP、5 GiB tmpfs 新目标、256 KiB DATA、1 MiB SO_RCVBUF 请求、每流 1.5 GB/s、CRC32C、1 MiB chunk、16 块 checkpoint、关闭压缩和 TLS、非持久化提交。RX/TX ring 1024/1024。R1 的源字节一致，R2 每个目标都是新 inode。共核集合为 R2 的 CPU 4/6/8/10，避核集合为 CPU 16/18/20/22。两组各四个独立物理核，均在网卡 NUMA 节点 0。两组实际执行 CPU 由 R2 watcher 验证。详细剖析按每个 lane 的 `lane_tid` 关联，准入组保留进程及线程实际 CPU，lane TID 绑定只在详细剖析记录中提供。

R2 用实时 RSS 和 TCP 四元组字段生成同一 source port plan，每个候选被动端口和 lane 八个本地候选，限定在 20000–32767。首轮和补测的 plan 快照指纹均为 `c36a5d2a9a0ee4f171cf1d7225868ea79d2677b06a16010e968f7f0bad13f5be`。预检包含当前路由、NIC、IRQ、RPS、NUMA 核/SMT 和候选生成，分别用时 0.459、0.497 s，按实验批次单列。每个进程读入和解析同一计划，计在任务墙钟内。每次源准备、独立 SHA 与清理计时另列。

| DATA lane | R2 RSS 队列 | R2 IRQ | 预检 IRQ CPU / SMT 同胞核 | SO_INCOMING_NAPI_ID |
| ---: | ---: | ---: | --- | ---: |
| 0 | 2 | 574 | 4 / 32 | 8195 |
| 1 | 3 | 575 | 6 / 38 | 8196 |
| 2 | 4 | 576 | 8 / 40 | 8197 |
| 3 | 5 | 577 | 10 / 42 | 8198 |

七份完整收据逐四元组都独立重算并命中队列 2/3/4/5，实际 incoming CPU/NAPI 与计划一致，每流终态 TCP 接收字节为 1,342,526,071。每个用于配对的 5 GiB 样本在四队列各收约 929k 包，同一队列两臂差值最大 0.034%。其他 RX 队列每队列至多 12 包。四个目标向量的 IRQ 增量集中在 CPU 4/6/8/10，原轮和补测的前后 `effective_affinity_list` 相同。两对剖析的应用核采样频率中位约 3.8 GHz，各 lane 均在对应 CPU 集内活动。实际端口、每 lane 的 TID、CPU 序列、NET_RX 和 IRQ 原始增量见样本 JSON 与 watcher JSONL。

## 整任务和逐 lane 结果

| 样本 | 共核 Gbps / s | 避核 Gbps / s | R1 实验 socket 重传，次数 / 字节 |
| --- | --- | --- | --- |
| 原 A，详细剖析 | 观察器退出，保留客户端终态 | 33.592 / 1.278558 | 共核观察不全，避核 2 / 1,096 |
| 补 A，详细剖析 AB | 29.846 / 1.439022 | 33.661 / 1.275961 | 共核 8 / 6,384，避核 1 / 168 |
| 原 B，详细剖析 BA | 30.278 / 1.418515 | 34.208 / 1.255530 | 共核 7 / 6,952，避核 4 / 3,360 |
| 正式准入 BA | 30.367 / 1.414332 | 34.488 / 1.245348 | 共核 4 / 3,648，避核 0 / 0 |

原 A 的共核客户端报告 V3 成功，R2 观察器先于预期退出且缺少完整收据，未取该样本组成配对。读取短寿命进程 `/proc` 时除了 `ENOENT` 也可能得到 `ESRCH`。修正后在独立目录只补 A 一对，原 A 与准入原样保留。七份完整收据均通过独立 SHA `867c60a763149bef989bd4f23ee180ee83022256ed1518841f6ee2e41b45f8c0`、树哈希 `crc32c:e66db251`、5,120 个 checkpoint、资源和清理。主要样本记录 `completed_files=1`、零恢复尝试，文件内容和 checkpoint 回读一致。中断恢复沿用相关 CTest。双端 OOB/missed、PHY、RX/TX 错误和 swap 增量均为零。只有准入避核臂通过零实验 socket 重传门。

| 详细剖析配对 | 两条最慢 lane 的平均 payload wall 之和，共核 → 避核 | 每范围 mmap 写平均 wall，共核 → 避核 | 整任务累计 physical mmap 写 CPU，共核 → 避核 |
| --- | ---: | ---: | ---: |
| 补 A | 206.0 → 241.3 ms | 565.5 → 475.1 ms | 3.813 → 3.208 s |
| 原 B | 204.8 → 240.0 ms | 562.9 → 467.9 ms | 3.798 → 3.207 s |

补 A 的共核组四 lane 的 payload 平均墙钟依次为 98.0/99.4/105.5/100.5 ms，避核为 119.5/120.1/121.2/117.3 ms。原 B 对应为 103.8/101.0/100.3/101.0 ms 和 120.1/119.9/119.8/116.9 ms。两臂的 mmap copy minor faults 都约 1,310,720 次。正式准入接收 CPU 由 1.015 降到 0.897 s/GiB，进程 RSS 峰值由 262,552 降到 261,056 KiB。CPU 跨线程可并行，逐范围墙钟不相加为任务时长。

共核组的有效载荷窗口内，R2 的 CPU 4/6/8/10 每核约 17.5k–20.9k 次目标 IRQ、23.0k–26.8k 次 NET_RX。避核组这些核仍处理对应 RX 队列，每核约 7.0k–8.3k 次目标 IRQ、13.6k–15.5k 次 NET_RX。避核组应用核也有其他 mlx5 向量，每核在整个观测窗约 9.3k–10.2k 次 IRQ，其他 RX 队列包量很低。向量支持 TX/RX 完成，仅凭 IRQ 和 NET_RX 无法把这部分全归 RX 或 TX。现有样本证实隔离了四条目标 DATA 流所在的 RX 物理核，剩余 CQ 工作、频率和缓存因素仍限制纯 IRQ 因果量的分解。两对诊断样本也有少量重传，最终吞吐仍按正式网络门判断。

## 事务映射生命周期短测

沿用同一个稀疏临时 inode，R2 固定 CPU 16/18/20/22，4 worker 各一块 64 MiB `MappedFileWindow`，写粒度 256 KiB，关闭详细剖析，keep/remap 三对交错。这次局部重访模拟任务内或恢复时对已写窗的再次映射，复用 V3 真实使用的写入类。V3 的租约、checkpoint、终态和文件树由互传收据与原恢复 CTest 提供，本机计时包含 `mkstemp/ftruncate`、实际写、独立读回校验、unmap 和删除，V3 提交路径不计入本机基准。必要的预热首写已计入 cold + warm worker 成本，跨窗读回和 remap 的间隙成本在完整进程累计范围内。

| 256 MiB 每阶段，中位数 | keep 同一存活映射 | remap 已驻留 inode |
| --- | ---: | ---: |
| cold worker CPU | 160.122 ms | 164.189 ms |
| warm worker CPU | 58.012 ms | 112.826 ms |
| cold + warm worker CPU | 218.134 ms | 277.556 ms |
| warm worker minor faults | 0 | 65,536 |
| 两阶段总墙钟，含读回与 close/unlink 开销 | 86.124 ms | 103.552 ms |

每份 cold 都有 65,536 次 minor fault，warm remap 也有 65,536 次。相近的数据量和后备页驻留状态下，重建映射增加约 55 ms 累计 warm CPU。该对照支持用 PTE 重建解释部分已驻留页开销。现有计时无法把 fault handling、页表处理、cache 和 memcpy 完全分开。先写再复用需要支付两次写路径，当前 V3 数据只需要一次有效首写。在相同的局部写计时下，218/278 ms 与 160/164 ms 的对照缺少正向收益。

## 复现与交接

CTest 在首轮发现已有 source port plan smoke 分批临时申请端口，释放第一批后第二批或 blocker 可能获得重复候选。将两组候选在 blocker 持有期间同时分配后，R1 原回归 11/11 通过，runner 单测 38/38 通过。补测工具实现后，source-plan/mapped-cost/mapped-lifecycle CTest 3/3 通过，双端同配置构建和相关 Python 编译通过。双端三个运行时二进制 SHA-256 已匹配，记录见 `matching-builds.json`。

以下是原执行命令。互传要求两端先固定到对应版本并用同配置构建。runner 保护已有目录，复跑需预先安排独立的 run ID 和目录。最后一条为 R2 本机短测的一臂，在空的本轮独占 `/dev/shm` 目录上执行 `keep/remap`、`remap/keep`、`keep/remap`。

```bash
cmake --build build -j 8
ctest --test-dir build --output-on-failure -R 'TcpSourcePortPlan|cpnetflux_source_port_plan|cpnetflux_receive_network_test|cpnetflux_large_data_receive_buffer|cpnetflux_mapped_download_(config|fault)_smoke'
ctest --test-dir build --output-on-failure -R 'cpnetflux_mapped_(cost_bench|lifecycle)_smoke|cpnetflux_source_port_plan_smoke'
python3 -B tools/perf/test_r770_annual_optimized_runner.py
CPNETFLUX_FORWARD_RUN=2026-12-07-r770-rx-irq-overlap-01 python3 -B tools/perf/run_r770_forward_path.py run d20a55b0039cf9169ec4e4e8f90e300329e6eb9f
CPNETFLUX_FORWARD_RUN=2026-12-07-r770-rx-irq-overlap-01-receipt python3 -B tools/perf/run_r770_forward_path.py run 9080d340bdc30c620b21378b61ea9698c886093e
taskset -c 16,18,20,22 build/cpnetflux-mapped-cost-bench --directory "$owned_tmpfs_dir" --bytes 268435456 --workers 4 --frame-bytes 262144 --profile off --window-revisit "$revisit"
```

原始证据位于两台服务器的 `/home/Su/experiments/CPNetFlux/2026-12-07-r770-rx-irq-overlap-01` 和同名前缀 `-receipt`。R1 保留每样本 JSON、双端 watcher、源 SHA、计划收据、IRQ 前后快照和 `postflight.json`，R2 保留原始客户端摘要与计划文本。本机 `keep-*`、`remap-*`、版本与清理收据在 R2 同名前缀 `-local`。源目标、实验凭据与 listener 已回收，生产 2121 的 PID/start ticks 核对一致，两份旧 worker-state 文件保留。

现场进入 40 Gbps 矩阵前仍需一对同配置样本零 OOB/missed、零新增实验 socket 重传且前向达到 35 Gbps。复核当前因果的最小附加观测是沿同一组四元组，对齐每队列 RX packets、R2 TX CQE、IRQ/NET_RX、每核调度与 lane mapped write。若需量化缺页/内存路径的 CPU 占比，硬依赖是现场授予可观测本次进程的 perf 权限或由管理员代采调用栈，当前 `perf_event_paranoid=4`。若要调查原始 48 Gbps 的 OOB，先由管理员提供隔离网络窗口，保持同方向、4 流、相同队列布局与 8 s 负载，采集设备队列丢包、补给和中断时序。只有计数定位后再由管理员对单个 RX 参数做基准/候选/回读恢复，保留本轮零错误门。现阶段前向默认配置继续以原 buffered inline mmap 为准。
