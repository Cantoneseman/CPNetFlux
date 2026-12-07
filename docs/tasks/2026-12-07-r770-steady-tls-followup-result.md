# R770 8 GiB 稳态与四流 TLS 验收

输入为 43ecb3d0fb87a246b674bc1a0f68b8af22a9b6e0。该阶段明文 5 GiB 五对候选中位前向 40.21、反向 40.30 Gbps，十次候选通过，继续作为已验收基线。此前 8 GiB 正式样本为 38.59 / 40.52 Gbps，前向约差 63 ms。此前独立 8 GiB 恢复正确性收据保留，恢复收据的网络口径见[上一轮结果](2026-12-07-r770-task-tail-result.md)。

运行时和 TLS 验收固定 60a9fa9ef6b3d0bac48a7a0e203805a516f9db98。无详细剖析的 8 GiB 复核固定 dec3ca04bce014cc09c8febf79aa272e9cd6a85c，该提交仅添加独立运行 ID 和双向门，运行时二进制相同。两端同配置 RelWithDebInfo/Ninja，TLS 与 RDMA 均编译启用，实际传输用 TCP。每方向显式绑定 192.168.100.1/2，接收 q2–q5 和 NIC 本地避核。两端 RX/TX ring 1024/1024。相同四流、256 KiB DATA、1 MiB SO_RCVBUF 请求、每流应用上限 1.5 GB/s、CRC32C、1 MiB chunk、16 块 checkpoint、压缩关闭、私有 tmpfs 大页冷目标及 buffered inline mmap。轻量客户端计时包括必要准备、挂载、CRC 和任务结束，独立 SHA-256、数据准备与清理另计。

## 明文 8 GiB

| 口径 | R1→R2 | R2→R1 |
| --- | --- | --- |
| 逐流诊断 | 39.485 Gbps / 1.740399 s，网络及完整性通过 | 41.462 Gbps / 1.657417 s，网络及完整性通过 |
| 关闭详细剖析正式复核 | 39.347 Gbps / 1.746514 s，网络及完整性通过，距 40 Gbps 约 28.5 ms | 41.347 Gbps / 1.662013 s，R1 OOB/missed 各 +92、R2 实验 socket 重传 +92（133,216 B），拒收 |

四份均完成 V3、独立 SHA-256 和 8,192 个 CRC32C 验证块。诊断收据不计正式吞吐门。正式复核未过双向稳态门。外层时间诊断前向 52.3 ms、反向 53.6 ms，正式前向 48.7 ms、反向 50.5 ms。新传输的树摘要源为 verified_chunks，约 5 ms。两项均无法解释本次的方向差异。

诊断按固定四元组关联 lane、64 MiB 采样点与 TCP 终态。表中顺序为发送端本地端口 61350–61353。R1→R2 对端端口 20048、23297、26399、29580，R2→R1 对端端口 20039、23237、26413、29585。两方向均命中计划的 q2–q5。每条 lane 正好两个 1 GiB range、8,192 个 DATA 帧、2,148,040,704 字节 DATA socket 载荷。发送记时取应用限速准入后写 socket 前和写完成，接收取 CRC 后映射写入前后。同主机按单调钟和同一四元组关联 socket watcher，跨主机按帧末偏移和 range 比较。用户态写完成表示数据已交给 TCP 栈。

| 诊断指标 | R1→R2 | R2→R1 |
| --- | --- | --- |
| 发送窗口受限累计，每流 ms | 147 / 137 / 183 / 128 | 41 / 44 / 46 / 58 |
| 第一轮收齐约 1 GiB 时每流窗口受限累计 | 约 16–28 ms | 约 4–12 ms |
| 发送完成跨度，第一轮 / 第二轮 | 762–780 / 871–880 ms | 约 758–772 / 784–804 ms |
| 映射写样本跨度，第一轮 / 第二轮 | 763–781 / 872–884 ms | 与发送阶段相近 |
| 每流 mapped-copy CPU | 360–374 ms/GiB | 209–211 ms/GiB |
| 最早和最晚 lane 完成差 | 约 9.8 ms | 约 21.1 ms |

前向四条流的主要额外等待均在第二轮。TCP 窗口受限时间增长、较小的可用发送窗口，以及 R2 每 GiB 的映射写 CPU 较高，共同支持接收侧回压是优先解释。R2 第一、第二轮每流 minor faults 分别约 512 / 513，R1 两轮均约 512。R2 的映射写 CPU 在第一轮已偏高，因此证据仍无法把后半程增长唯一归因于复制、缓存或页管理，采样间隔也无法定位具体 ACK 或窗口更新。各 lane 等量且新样本首末完成差较小，单个最慢 range 解释不了整段差距。窗口受限时间可与发送准备及其他流重叠。

### 冷写复制候选

在 R2 同四个接收核 16、18、20、22 对同一个写入实现做进程级对照。每次新建私有 tmpfs 挂载与冷事务目标，四个 worker 共写入 2 GiB、256 KiB 一次。候选将 glibc non-temporal threshold 从加载器回读的 0x2500000 调至 0x20000，希望减少冷目标流式复制造成的缓存流量。该参数回读并不证明具体使用了哪条机器指令。

| 顺序 | 默认 cold write wall | 候选 cold write wall |
| --- | ---: | ---: |
| 默认 / 候选 | 212.44 ms | 276.36 ms |
| 候选 / 默认 | 211.43 ms | 271.69 ms |
| 默认 / 候选 | 210.28 ms | 280.26 ms |

默认/候选进程 CPU 中位为 0.838 / 1.099 s，均为 1,024–1,025 次 minor faults，0 次 major faults。六次写入和内容检查均通过，每个目标和私有挂载已撤除。候选三对均慢约 60–70 ms，拒收，未启用环境参数或改动明文接收路径。若后续开展新候选，优先使用受控 8 GiB 冷目标比较 R2 各 range 的有效复制带宽、CPU 频率、NUMA 页归属与内存带宽，同时保留同四元组协议观察。后续候选需先量化可收回的单向 28.5–63 ms，并用完整任务双向验收。反向的新 92 次 OOB/missed 需独立定位到 RX 队列和受控链路时段。

## 通用四 DATA 流 TLS

历史前向两次拒收都是发送端同一条 DATA socket 增加一次重传、760 B，接收端 NIC OOB/missed 为零。第一次 61353→29580（q5）的最后无重传/首次观测到重传时累计已 ACK 218,901,761 / 407,321,217 B，区间约 145 ms。第二次 61351→23297（q3）为 1,008,559,208 / 1,142,404,336 B，区间约 121 ms。每流终态累计 ACK 约 1,344,444,116 B。两次增加都处于主体 DATA 发送过程中。采样没有 TCP 段级证据，触发原因仍未知。

发端显式设置 CPNETFLUX_TCP_KERNEL_PACING_BYTES_PER_SECOND=layered-tls-2000000000 时，V3 要求四条未压缩的 TLS DATA TCP 连接，并给这些 socket 设置和读取 SO_MAX_PACING_RATE。本轮 DATA 帧为 256 KiB，各 socket 回读 2,000,000,000 B/s，并同时验证 1,500,000,000 B/s 应用限速已启用。TCP 选项作用于承载 TLS 的原生 fd，控制连接不参与。模式默认关闭。保留 token、控制 TLS、DATA TLS、完整 CRC32C、现有错误和恢复逻辑。双端使用同一固定运行时。

| 方向 | 5 GiB 开启平滑 Gbps | 同窗口关闭平滑 Gbps |
| --- | --- | --- |
| R1→R2 | 32.491 / 32.192 / 32.341 | 32.213 |
| R2→R1 | 32.263 / 34.552 / 33.558 | 33.610 |

八份均通过控制与 DATA TLS、V3 终态、独立 SHA-256、5,120 块 CRC32C、四个 RX 队列、资源及清理。两端逐实验 socket 重传、NIC RX/TX 失误、OOB/missed 均为零。六份开启样本分别满足每方向三次、至少 30 Gbps，阶段通过。两份关闭对照也通过，因此本轮证实配置兼容及达标，现有样本不足以证明平滑提高吞吐或降低重传概率。R770 受管站点的双向功能和 1 GiB 独立基线继续引用上轮结果，通用 TLS 收据不用于替代广州现场验收。

## 构建、复现与清理

两端固定版本运行时三件套 SHA-256 相同，顺序为服务器、下载、上传。

    720e9f2904bd38b8402864e86bb028f4a9d9a5469e058cce79263d858c3a648f
    2b4da5c0420ab6cfb5382160f8cf22f66ec95a299329db23b765076b1ee26240
    65c135c87dfc04319add587df93e6124738c75e67910abbfb3d34e7ab5c8911e

构建到三运行时目标通过。相关 CTest 25/25，包括 kernel pacing、应用 pacer、TLS 大 DATA 舒适区、站点工作流。runner 单测 39/39，Python 编译、shell 语法和新阶段门分支检查通过。另在本机实际 TLS socket 组上中断并恢复 512 MiB，16 块已持久化且恢复跳过 16 MiB，最终 512 块和外部 SHA-256 均通过。两次连接共八个 TLS socket 回读 kernel ceiling，接收端读回四条 lane 的实际 socket buffer 均为 2 MiB。

    cd /home/Su/projects/CPNetFlux
    cmake --build build --parallel 4 --target cpnetflux-gridftp-server cpnetflux-tree-download-client cpnetflux-tree-upload-client
    ctest --test-dir build --output-on-failure -R 'KernelPacing|SenderPac|tls_large_data_comfort|site_agent_workflow'
    python3 -B tools/perf/test_r770_annual_optimized_runner.py
    # 每条 runner 命令在对应的两端固定提交下单独执行，使用新证据目录。
    CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tail-steady-profile \
        python3 -B tools/perf/run_r770_cold_thp.py run 60a9fa9ef6b3d0bac48a7a0e203805a516f9db98
    CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tail-tls-smoothing \
        python3 -B tools/perf/run_r770_cold_thp.py run 60a9fa9ef6b3d0bac48a7a0e203805a516f9db98
    CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tail-steady-recheck \
        python3 -B tools/perf/run_r770_cold_thp.py run dec3ca04bce014cc09c8febf79aa272e9cd6a85c

每个运行 ID 在 R1 的 /home/Su/experiments/CPNetFlux/ 下有独立的 preflight、matching-builds、逐样本验收、网络和 socket 时序以及 postflight。发送服务原始日志保存在对应发送端。R2 复制证据在 /home/Su/experiments/CPNetFlux/2026-12-07-r770-steady-tls-followup/copy-probe/，session.log 含执行命令、参数回读和清理。双端三个 postflight 均确认实验数据、凭据和监听已回收，私有挂载已撤除，原有生产服务身份一致。

## 45–50 Gbps 与现场

四流乘每流 1.5 GB/s 的 DATA 有效载荷预算为 48 Gbps。50 Gbps 必须先提升或扩展这一预算。当前 45 Gbps 在预算内，但仍比明文 5 GiB 的合格中位高约 12%，5 GiB 整任务需约 0.954 s。既有 raw 0.300 s 的干净实收为 47.995 Gbps，两方向 raw 的约 1/8 s 结果接近 48 Gbps 时均出现 OOB/missed，前向 +147/+575、反向 +323/+11,068，逐连接同时见重传。约 100 ms 的发端区间峰值为 49.52 / 53.08 Gbps。现有证据表明设备接收队列在较长高负载下有风险，且 V3 前向另有接收窗口和映射写代价。100 ms 采样无法确定微秒级突发触发机制。[原始 TCP 对照](2026-12-07-r770-forward-path-02-result.md)及[已验证出队控制](2026-12-07-r770-tx-burst-diagnosis-result.md)。

[100G 专线与真实存储现场步骤](../release/100G_FIELD_ACCEPTANCE.md)包含绑定命令、实际良吞吐与持久化容量、身份、部署与现场权限要求。
