# R770 前向大文件方向差异结果

## 判定

R770-1 → R770-2 的约 20 Gbps 在 V3 的三次未绑核样本中复现。双向四流原始 TCP 均实收约 48 Gbps。已证实接收进程的 CPU 放置能缓解前向 V3 瓶颈。将 R2 的下载进程限在 NIC 所在 NUMA 节点的 8 个物理核后，详细剖析对照为 19.729 → 27.359 Gbps，关闭应用详细剖析后的准入样本为 29.210 Gbps。准入未达到预设的 35 Gbps，同轮未绑核对照另因一次重传被拒收。默认接收配置保留。双向 40 Gbps 目标未验收，5 GiB 双向各五对、长稳态、通用 TLS 和受管多流仍待准入。

## 版本、口径与门槛

输入为 `a240ba24cf95189829cd1c0695569b7cf18601a3`。部署版本依次为 `e8a9282f6778c8290d4a2b13ca940637df49d5d0`（方向诊断）、`caed370e45f1b290655903fb079d446764c78cb0`（绑核诊断）和 `5205e3d4a961190269269355092501e2c2fa44d4`（正式准入）。每次均在 R1 固定并推送，再在 R2 快进和构建。两端版本、构建配置与三个运行时 SHA-256 在各运行的 `matching-builds.json` 中核对一致。变更限于 [任务范围](2026-12-07-r770-forward-path-02.md) 中列出的诊断源码、runner 和文档。绑核通过 runner 内的 `taskset` 生效，范围是本轮 R2 下载进程及其线程。

| `build/` 中的程序 | 双端 SHA-256 |
| --- | --- |
| `cpnetflux-gridftp-server` | `c2d6d82f5c8194a1ecff6434ab821cc5a70b70e32534d1b98e6da407d5241a26` |
| `cpnetflux-tree-download-client` | `a182e51f753ef7b4bfe2ba357573841cb0126d12dedcb5a4d9bbf959a05518d1` |
| `cpnetflux-tree-upload-client` | `493390f8c868b106f240feadfde1f9044c4910f47b83842aa7e87be73e636f61` |

实验两端使用 `eno17095np0` 和 `192.168.100.1/2` 直连并显式绑定，RX/TX ring 为 1024/1024。V3 使用四 TCP 流、buffered inline mmap、tmpfs 冷目标、256 KiB DATA、1 MiB SO_RCVBUF 请求、每流 1.5 GB/s、CRC32C、1 MiB chunk、16 块 checkpoint、关闭压缩、控制及数据 TLS 关闭，非持久化提交。整任务按有效 5 GiB 除以接收客户端从启动至退出的墙钟时间，包含建连和任务完成。源准备、外部 SHA-256 与清理另计，raw 按接收端 DATA 区间计算。正式准入要求同轮两臂均通过 V3 终态、SHA、5,120 个 chunk、清理、资源、NIC、逐实验 socket 重传和 swap 门，候选需达到至少 35 Gbps 并有提升。

## 原始 TCP 与网络限制

四流每流目标 12 Gbps，使用 256 KiB 写块、1 MiB socket buffer 请求和 175 µs pacing timer。OOB 与 missed 为两个计数分别出现的相同增量。表中重传为发送端实验 socket 累计，两个 8 s 样本的接收端另各记录一次零 payload 字节的重传。

| 方向 | 接收区间 s | 实收字节 | Gbps | 接收 OOB / missed | 发送重传 | 接收 RSS 队列 |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| R1 → R2 | 1.000128 | 6,000,214,016 | 47.996 | 147 / 147 | 147 | 20, 31, 42, 60 |
| R1 → R2 | 8.000129 | 48,000,401,408 | 48.000 | 575 / 575 | 579 | 41, 11, 44, 40 |
| R2 → R1 | 1.000124 | 6,001,000,448 | 48.002 | 323 / 323 | 323 | 11, 0, 21, 13 |
| R2 → R1 | 8.000132 | 47,998,304,256 | 47.998 | 11,068 / 11,068 | 11,070 | 10, 13, 11, 10 |

四个 raw 样本均完成数据收发且因网络门拒收。前向 8 s 的四条 DATA 四元组从 `192.168.100.1:45596` 分别到 `192.168.100.2:{34121,34275,37109,51621}`，各队列约 833 万包。反向四条到 `192.168.100.1:{38363,39955,46927,59715}`，两个流落到 R1 队列 10，队列 10 约 1,661 万包，队列 13 与 11 各约 833 万包。反向队列 10 的两个流各有 5,406、5,244 次重传，另两流为 293、127 次。短样本 RSS 分散仍有 OOB，队列重叠是反向长样本丢包加重的线索，所占贡献待隔离对照。

前向 raw 的约 7.53 s 持续活动窗口中，R2 的 NET_RX 主核 19/17/25/22 分别增加约 179k/168k/165k/159k，NIC MSI IRQ 增量约 130k/111k/111k/102k。反向约 7.56 s 窗口 R1 的 NET_RX 主核 10/13/11 增量约 254k/161k/157k，相应 NIC IRQ 约 33k/103k/99k。两方向 raw 的 DATA socket 活动期，发送在途估计 `unacked × snd_mss` 中位数约 255/257 KiB，`snd_wnd` 约 1,503/1,504 KiB，`notsent_bytes` 中位数为 0，逐流 `rwnd_limited/busy_time` 为 1.83%–6.56% / 0%–2.91%。iperf 约 100 ms 的发送侧区间峰值前向 49.52、反向 53.08 Gbps，watch 实际间隔中位约 44–54 ms。微秒级突发与每个 OOB 事件的时间关系仍未量到。

## V3 方向差异

| 指标 | R1 → R2 | R2 → R1 |
| --- | ---: | ---: |
| 整任务 Gbps | 20.505（诊断） | 37.581（通过） |
| 整任务墙钟 s | 2.095 | 1.143 |
| 接收 CPU s/GiB | 1.479 | 0.831 |
| 接收范围平均墙钟 s | 0.963 | 0.553 |
| 其中映射写平均墙钟 s | 0.748 | 0.416 |
| 接收 payload I/O 平均墙钟 s | 0.191 | 0.116 |
| 接收 lane 平均 CPU s/范围 | 0.916 | 0.513 |
| 累计 physical mapped-write CPU s | 5.397 | 2.855 |
| 累计 socket read / CRC CPU s | 1.507 / 0.119 | 0.908 / 0.099 |
| 发送源读取 / socket 写平均墙钟 s/范围 | 0.206 / 0.789 | 0.203 / 0.341 |
| 发送 pipeline 等生产者平均 s/范围 | 0.0006 | 0.0005 |
| 发送端首至末 DATA admission s | 2.066 | 1.124 |
| 发送逐 DATA socket 的 `rwnd_limited/busy_time` | 99.44%–99.66% | 98.28%–98.62% |

每份 5 GiB 样本覆盖四 lane、八个范围。各范围的 CPU 与墙钟会并行重叠。两次 V3 的文件 SHA、5,120 个块和 V3 终态通过，NIC OOB/missed 均为零。前向有两次发送 socket 重传（2,264 字节），仅用于归因。另有无该异常的 19.729 Gbps 未绑核样本，前向低速可在零重传时复现。前向 DATA 活动期发送 `snd_wnd` 与在途估计中位数均约 253 KiB，尚未发送的 TCP 排队数据约 1,852 KiB。源读取墙钟相近，发送端主要随接收端消耗速度受限。

R1 是单 NUMA 节点。R2 有两个 NUMA 节点，NIC PCI `0000:0b:00.0` 属于节点 0。前向 V3 在四个不同接收队列 54/23/40/22 上运行，队列各约 929k 包。R2 的主要 NET_RX 核 44/46/45/17 分别约 19.5k/17.4k/16.5k/16.2k 次，NIC IRQ 同窗约 11.3k/8.8k/8.4k/8.4k。接收 lane 实际运行过 CPU 53、55 等节点 1 核。约 1.97 s 活动窗口内 R2 的 CPU 53/18/55/22 忙碌度为 94%/85%/80%/65%，这些核按 sysfs 采样的频率中位数均约 3.8 GHz。lane runqueue 增量约 1–2 ms。证据指向 R2 接收服务，特别是 mmap 写入 CPU 及其持续时间。前后向累计状态 CPU 为 0.008/0.008 s，租约 CPU 为 0.031/0.024 s，Entry 锁等待墙钟为 0.365/0.315 s，锁持有为 0.192/0.146 s。锁开销跨 lane 累计。源读取、这些锁/状态差以及两次重传难以解释本轮约一秒的方向差。单独的硬件 IRQ 竞争、频率限制或跨 NUMA 内存访问占比仍无法量化。

复用 R2 本机 `MappedFileWindow` 六次微基准。两个节点各三次，1 GiB、四 worker、256 KiB 每次写，cold CPU 中位数 0.684/0.676 s，同一存活映射的 warm 覆写为 0.229/0.231 s，cold 每次 262,144 次 minor fault，warm 为零。该对照确认首次写路径成本，在本机每组由自身首次触页，不覆盖 V3 的 socket 到映射、IRQ 和线程迁移。上一轮真实事务文件驻留对照还需 2.212 s 准备，剔除准备后，该反向诊断的 DATA 和进程时间也没有缩短。绑核两臂的缺页次数接近，尚不能把收益折算成减少的缺页。见 [上一轮结果](2026-12-07-r770-large-file-headroom-01-result.md)。

## 进程亲和性候选

仅在 R2 用 `taskset -c 4,6,8,12,14,16,20,24` 启动下载客户端。依据双端 `lscpu` 和 R2 NIC 拓扑选择这组 NIC 本地的不同物理核。发送端、连接参数、pacing、校验、安全选项、checkpoint 与冷目标条件一致。实际四元组与 RSS 队列随连接变化。对照支持进程放置能降低接收成本，单对样本和自然 RSS 变化限制了对 NUMA、cache、IRQ 共核贡献的独立归因。

| 5 GiB R1 → R2 | Gbps | 接收 CPU s/GiB | 接收 RSS 峰值 KiB | 接收 minor faults | 结果 |
| --- | ---: | ---: | ---: | ---: | --- |
| 剖析，未绑核 | 19.729 | 1.556 | 239,196 | 1,329,224 | 网络及完整性通过 |
| 剖析，绑核 | 27.359 | 1.041 | 262,844 | 1,324,789 | 网络及完整性通过 |
| 准入，未绑核 | 20.769 | 1.468 | 252,188 | 1,326,132 | V3/完整性通过，R1 实验 socket 重传 1 次、1,328 字节 |
| 准入，绑核 | 29.210 | 1.038 | 248,188 | 1,327,676 | 网络及完整性通过，低于 35 Gbps |

第一对两臂均干净，绑核增益 38.7%，physical mapped-write CPU 从 5.463 s 降至 3.330 s，映射写平均墙钟 0.755 → 0.472 s。映射内复制计数的 minor fault 分别为 1,310,785 和 1,310,723。未绑核和绑核 RSS 分别为 38/51/21/5 与 3/7/32/40。正式准入关闭详细应用剖析，观察方向与接收 CPU 的变化一致。观察器显示绑核组四条 DATA 流仍有 99.04%–99.51% 的发送忙碌时间受接收窗口限制，R2 主要工作核 6/12/8/14 在约 1.36 s 活动窗口中忙碌度为 95%/94%/95%/79%。29.210 Gbps 对应 1.470 s。按相同 5 GiB 计时，35 Gbps 需要约 1.227 s，40 Gbps 需要约 1.074 s。

绑核剖析样本的 lane 1/2 与 lane 0/3 存在可区分的差异。下表为同一个样本，每条 lane 接收两个范围，数值为每范围平均墙钟。

| lane | R2 实际采样 CPU | 源读 / socket 写 s | payload 读 / mmap 写 s | 范围 s |
| --- | --- | ---: | ---: | ---: |
| 0 | 12 | 0.213 / 0.427 | 0.104 / 0.461 | 0.588 |
| 1 | 4、6 | 0.210 / 0.598 | 0.267 / 0.484 | 0.775 |
| 2 | 14、16 | 0.206 / 0.599 | 0.265 / 0.479 | 0.768 |
| 3 | 20 | 0.153 / 0.419 | 0.106 / 0.464 | 0.590 |

较慢 lane 活动的 CPU 6/14 同时出现约 17.6k/18.0k NIC IRQ，以及约 24.7k/24.8k NET_RX 次数。`mlx5_comp3` / `mlx5_comp7` 与本轮预测的 RSS 队列 3/7 一致。CPU 12/20 也有 NIC 完成中断，但接收 payload 等待较短。该样本支持检查应用与网络处理共核的效果，仍需同一 NUMA 节点且 RSS 分布可核验的配对才能归因。

准入两份目标使用不同事务文件，独立 SHA-256 均为 `867c60a763149bef989bd4f23ee180ee83022256ed1518841f6ee2e41b45f8c0`，各 5,120 块并记录 V3 终态 `pass`、零恢复尝试。相关中断恢复由 CTest 复核。同轮 PHY/NIC 错误、OOB/missed 和 swap 均无增量，最低 MemAvailable 约 112.1 GiB（R1）、52.1 GiB（R2）。绑核样本实验 socket 两端观察均完整且重传为零。主机级 `Tcp.RetransSegs` 覆盖所有连接，未绑核 R1/R2 分别增加 4/0，绑核为 1/1。样本判定按预先固定的实验 socket 和 NIC 门执行。

## 复现与交接

在 `/home/Su/projects/CPNetFlux` 两端构建固定版本。测试运行完成，R1 相关 CTest 11/11、runner 单测 38/38，双端 Python 语法检查和双端 socket 观察器 loopback 通过。CTest 包含 256 KiB DATA mmap、TLS、缓冲以及中断恢复。取各阶段的固定 SHA，在 R1 串行运行以下入口。下面是已执行命令，运行路径含固定 run ID。复跑前为证据和临时数据准备新 run ID，保留三个原始目录及其 postflight。

```bash
cmake --build build -j 8
ctest --test-dir build --output-on-failure -R 'FramedDataSocketTest.SenderPacingRejects|cpnetflux_mapped_download_(config|fault)_smoke|cpnetflux_tls_large_data_comfort_smoke|cpnetflux_large_data_(smoke|ab_test|interrupted_resume_smoke|receive_buffer_smoke|receive_buffer_resume_smoke)|cpnetflux_receive_network_test'
python3 -B tools/perf/test_r770_annual_optimized_runner.py
python3 -m py_compile tools/perf/{run_r770_forward_path,run_r770_large_file_headroom,r770_annual_optimized_node,r770_tcp_diag}.py
CPNETFLUX_FORWARD_RUN=2026-12-07-r770-forward-path-02 python3 -B tools/perf/run_r770_forward_path.py run e8a9282f6778c8290d4a2b13ca940637df49d5d0
CPNETFLUX_FORWARD_RUN=2026-12-07-r770-forward-path-affinity python3 -B tools/perf/run_r770_forward_path.py run caed370e45f1b290655903fb079d446764c78cb0
CPNETFLUX_FORWARD_RUN=2026-12-07-r770-forward-path-admission python3 -B tools/perf/run_r770_forward_path.py run 5205e3d4a961190269269355092501e2c2fa44d4
```

原始记录位于两台服务器 `/home/Su/experiments/CPNetFlux/` 下的 `2026-12-07-r770-forward-path-02`、`2026-12-07-r770-forward-path-affinity`、`2026-12-07-r770-forward-path-admission`。R1 有控制端每样本 JSON、双端 watcher JSONL、`preflight.json`、`host-inventory.json`、`matching-builds.json`、`postflight.json`。客户端日志/摘要、服务日志与进程计数位于对应机器。R2 本机微基准目录为 `2026-12-07-r770-large-file-headroom-r2-local`。三阶段 postflight 均确认 payload、临时凭据、实验 listener 和配套目录清理成功，记录了剩余 tmpfs 空间，生产 2121 listener 的 identity 一致。两端网络、IRQ/RSS 与内核配置按原状运行。

下一项软件验证可保持 NIC 本地 NUMA，用进程亲和性避开实际活跃 RX IRQ 的物理核及 SMT sibling，对照 lane 1/2 的 payload 等待，并核验 RSS 无重叠、每流字节相近。其次在真实事务文件、同一生命周期的 `MappedFileWindow` 上拆分首次写的页分配、PTE 建立和复制成本。候选把必要准备计入整任务并覆盖中断恢复，通过局部门后先争取 35 Gbps。45–50 Gbps 则需要现场有可隔离的 RX 诊断窗口。最小验证是在同一方向和固定 offered load 的 8 s raw 复核中，对齐四元组、每队列包量、每核 IRQ/NET_RX 和各流重传；必要时由管理员在受影响接收端对一种 RX 参数做单变量对照并恢复。当前 48 Gbps 收流的 OOB 给出了这个依赖，稳定可验收的上限仍待测定。
