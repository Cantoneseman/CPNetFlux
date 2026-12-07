# R770 发送突发诊断、四流 TLS 与恢复结果

2026-12-07。输入 5589c42c144a622fdea4190dd34997735dff9df9。R770-1 独占写入，R770-2 同提交构建。所有互连绑定 192.168.100.1/2，双端 ring 1024/1024，沿用 mq 根队列和 fq_codel 子队列、生产 2121。负载独立使用 tmpfs；双端发载前读取三次连续链路字节计数并检查活动连接，测试器另外检查两端资源、连接和计数。普通与大页配对均使用新建目标和受限私有挂载，整任务包含候选所需准备。沿用 V3 四流、256 KiB DATA、1 MiB SO_RCVBUF 请求、每流应用 pacing 1.5 GB/s、CRC32C、1 MiB 块、每 16 块 checkpoint、压缩关闭。吞吐是任务有效字节除以完整任务时间，以十进制 Gbps 表示。

## 明文短测与发送 socket 候选

1 GiB 初筛，依次为普通页、大页、无初始相位的大页、无初始相位的大页、大页、普通页，任务速率为 21.70、26.59、26.72、26.17、26.74、22.80。首个大页样本 R2 RX missed 与 OOB 同增 535，R1 的 TCP 重传在 DATA socket 共 535；发送侧跟踪在首个 application admission 后约 17.17 ms 已看到重传。第二个大页样本重传为零，连接观察发现五条数据连接，按四条的预设门拒收。两次无初始相位的样本均零重传，任务时间无稳定提升。两个普通页样本分别有 4、1 次 DATA 重传。现有初始相位以各 lane 首次调用为起点，配置偏移约为 0、43.7、87.4、131.1 µs，实测无相位组首次 admission 跨度小于 14 µs。相位观测不等于整个数据阶段的出队相位。

首个大页拒收样本实际使用 q2–q5，R2 首轮的 incoming CPU 为 4、6、8、10，接收进程绑在 16、18、20、22。四个 incoming CPU 的 NIC IRQ 增量分别为 2407、2024、1903、1686，NET_RX 增量为 3663、3332、3403、3338。实际 NAPI ID 和四元组见 plain-rx-cpu.txt 及原始收据。发送端记录 net_dev_queue 和 net_dev_start_xmit，以 100 µs 桶统计驱动提交的 skb 字节。首个大页的 P99 为 1.295 MB，第二个为 0.983 MB，无初始相位为 1.012/0.980 MB。计数关联支持优先削峰。NIC 错误是任务区间增量，收包核的采样尺度约 100 ms，驱动事件仍受 GSO 影响，不能据此给单个 RX 队列或线上单包定因。

唯一发送候选是 CPNETFLUX_TCP_KERNEL_PACING_BYTES_PER_SECOND=layered-2000000000。它为四条明文 TCP DATA socket 叠加 2 GB/s kernel ceiling，四路应用 pacing 保持原值。四条均回读实际 ceiling。共用任务预算、TLS、压缩和 RDMA 继续由 guard 排除；V3 数据帧与恢复逻辑原样。候选与 CPNETFLUX_EXPERIMENTAL_SENDER_PHASE 的诊断开关均为显式配置，默认不开启新增模式。

| 方向与负载 | 样本顺序 | 任务速率 Gbps | R2 missed / OOB、R1 DATA 重传 |
| --- | --- | --- | --- |
| R1→R2，1 GiB | 对照、候选、候选、对照 | 26.437、26.763、27.101、26.930 | 233、0、0、44，三项每行相同 |
| R1→R2，5 GiB | 对照、候选、候选、对照 | 38.309、38.016、37.641、39.363 | 346、0、0、242，三项每行相同 |

1 GiB 两个候选均通过网络、正确性和资源门。驱动提交 P99 从对照的 1.129/1.177 MB 降到 0.848/0.848 MB，重传归零，完成时间中位从约 0.3220 s 降到约 0.3190 s，因而进入 5 GiB。5 GiB 两个候选均通过 SHA、5120 个块、网络、资源和清理门，前向干净中位为 37.828 Gbps，比两次拒收对照的诊断中位 38.836 低约 2.6%。拒收对照仅用于候选门的诊断比较。候选通过前向 35 的单臂门，未通过整任务中位改善条件，保留 opt-in。由实测中位约 1.135 s 到单次 40 Gbps 要求的 1.074 s 仍差约 61 ms。双向各五对 40 Gbps、达标后的 8 GiB 稳态均没触发。

## 通用四流 TLS

两个方向分别按普通页、大页、大页、普通页交错。先以 1 GiB 试跑，双向四个大页样本均零重传；5 GiB 采用同一控制与数据 TLS、token、直连及业务配置。每组都计入冷页及 setup。原始目标为两向双大页样本达到 30 Gbps 且零网络错误。

| 方向 | 普通页，Gbps（DATA 重传次数） | 大页，Gbps（DATA 重传次数） |
| --- | --- | --- |
| R1→R2 | 27.18 (2)，26.14 (4) | 28.76 (1)，32.26 (0) |
| R2→R1 | 27.87 (9)，28.53 (3) | 31.82 (0)，30.78 (0) |

八次均通过 SHA、块校验和资源收据，八次 NIC OOB 与 missed 都为零。三次大页任务同时达到 30 Gbps 和零重传，前向另一次 1 次重传拒收，双向 30 Gbps 完整验收未通过。5 GiB 接收系统 CPU 正向由 4.13/4.29 s 降为 2.90/2.82 s，反向由 3.79/3.78 s 降为 2.45/2.33 s。进程 minor faults 约 133 万降至 1.8–2.1 万。

逐 socket destroy 收据的 DATA 重传和发送端实验连接总计完全相等，控制连接为零。复核每个 cookie 的首次正值和前一个零值，18/19 次最终累计重传来自在对应 lane 最后一次 DATA admission 前已观测到正值的连接。该数字按连接终态计数，单次重传的时刻无法全部从快照确定。另一个前向普通页事件只能定位在最后一次 admission 前约 96 ms 到后约 14 ms（两种时钟按快照估算） 的窗口，当时取到的是关闭时快照，无法分清数据尾段或关闭。各 lane 端口、计数、字节和时间窗见 tls-phase-and-retrans.jsonl。

四个独立 1 GiB 剖析样本使用 797 Hz 的进程树 cycles，汇总时只取该次唯一的下载进程及其线程。第一轮 namespace 内的 sudo 被 no_new_privs 拒绝，未发送负载；修复把 perf 放到 namespace 外，接收仍以 Su 和 no_new_privs 运行。重试四次完成，第一项有 1 次重传。强观测样本仅供 CPU 归因。下表是四 lane 软件计时合计秒，统计复制含缺页的 mapped write 包装；线程 CPU 可重叠。

| 方向 | 页策略 | 接收 socket 读取 | 物理 mapped write | 接收 CRC | 发送文件读 | 发送 socket 写 | copy 包装 minor faults |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| R1→R2 | never | 0.365 | 0.620 | 0.015 | 0.265 | 0.772 | 262144 |
| R1→R2 | within_size | 0.414 | 0.342 | 0.015 | 0.257 | 0.669 | 512 |
| R2→R1 | never | 0.362 | 0.542 | 0.015 | 0.325 | 0.813 | 262144 |
| R2→R1 | within_size | 0.476 | 0.214 | 0.015 | 0.287 | 0.756 | 512 |

按表顺序，接收进程 cycles 栈分别 960、876、1047、890 个样本。按周期权重，带 shmem 缺页栈占 35.04/21.53/38.44/32.44%，可定位的 mapped copy 叶节点占 2.38/7.77/2.20/8.96%，TCP read 内核栈占 20.45/39.66/20.84/29.86%。TLS 读取/记录可见栈占 5.16/8.71/4.11/6.71%；其余 9.66%–12.27% 的 libcrypto/libssl 叶节点无法解析到函数，无法给出纯密码学周期比例。无归因叶节点另占 0.26%–0.56%。正向即使启用大页仍需复核偶发 DATA 重传，后续可用对应构建的调试符号拆分 TLS 记录复制、解密与内核 TCP 读取。当前证据不足以选择单纯换密码算法。

## 独立正确性

- 8 GiB R2→R1，CRC32C 事务记录达到 16 块后终止自有客户端，在同一事务恢复时跳过 16,777,216 字节，最终 8192 块及独立 SHA-256 通过。双方无 NIC error/OOB 或交换写出。区间全主机 TCP 重传为 R1 +1、R2 +8，此正确性任务没有逐连接归因。两端回收 payload、证书及测试监听，生产服务保留。这是独立中断恢复；原 runner 的 -long 目录已用于这项证据，正式稳态需独立 ID。
- 星光受管站点 CLI 在 R770 已配对双站用双向控制和数据 mTLS 验证了四流真实上传及下载，8×4 MiB，约 0.102/0.101 s。两次摘要都验证 TLS 和四个 DATA 连接，三份独立逐文件 SHA-256 相同。实验服务、证书、数据回收。初次 SSH 清理后 R2 尚有两个本轮进程，核实身份再只停这两个，生产 2121 保留。本轮证据覆盖站点 CLI 的受管路径，广州星光生产网关联调和受管大文件吞吐仍待验收。

## 复现、代码与原始证据

实验总目录 /home/Su/experiments/CPNetFlux。运行前验证固定提交、两端 cmake --build build --parallel 8 及同名 node receipt 内容全等。从 R770-1 项目根执行对应阶段：

    CPNETFLUX_COLD_THP_RUN=<完整运行ID> python3 -B tools/perf/run_r770_cold_thp.py node receipt <40位SHA>
    CPNETFLUX_COLD_THP_RUN=<完整运行ID> python3 -B tools/perf/run_r770_cold_thp.py run <40位SHA>
    ctest --test-dir build --output-on-failure -R 'SenderPac|KernelPacing|tls_large_data_comfort|site_agent_workflow'
    (cd tools/perf && PYTHONDONTWRITEBYTECODE=1 python3 -m unittest test_r770_annual_optimized_runner)
    bash -n tools/perf/run_r770_cold_thp_receiver.sh

| 固定提交 | 运行 ID 使用共同前缀 2026-12-07-r770-cold-thp-admission-01 |
| --- | --- |
| c9fa4885ae6172a842c1068cd48d0ab41005fdf7 | -short、-short-tls |
| 3c70446783fef86c6612dc342b772e4675d01db4 | -short-egress |
| 70659c15c90358bdb1af04a7afc3ef91b356dcaa | -egress、-long（只含恢复）、星光 site 子目录 |
| b7f9a8a1b3fc66290f4cb13f5fe715d197cb2524 | -tls-pages |
| d3da91df1fe086674cd436ebf7dea63f7aff2afe | -tls-profile（连接前失败，留档） |
| 6ab6c1699c2b1c4f42157035477ac2ed8ca7fb63 | -tls-profile-retry |

每个运行目录保留 matching-builds.json、逐样本正式收据与拒收原因、watch JSONL 和清理信息。2026-12-07-r770-tx-burst-diagnosis 目录保留两端 build JSON、连续空载检查、tx.bt、tx-r1.log、egress-r1.log、egress-timing.txt、plain-rx-cpu.txt、TLS 剖析与重传汇总、site 和 recovery8。site/launch-as-run.sh.txt 留存实际命令，remote-cleanup-verified.log 记录两步回收，recovery8/recovery.py 留存恢复驱动。原始 perf.data 分布在实际接收主机的 -tls-profile-retry 目录。最终代码主改动位于 src/core/io/persistent_tree_transfer.cpp；运行注册、私有挂载及观测改动在 tools/perf。24 项 CTest、39 项 Python runner 单测与 shell 语法检查通过；运行时 server/download/upload SHA-256 分别为 259f65196e88d39bfa72855ef3e386117ec9aac05be7ce919a9fd2426124ae85、a855fee86bb9f0251adfaae2355b5ec5074c7cb90c1b9bd72024a70cbfcb254c、ce7b70f0e302955080d1aecdd63125840db0bdc4926fdeb31c4b9a392aa2f27f。

保留当前默认。明文 40 Gbps 的前置是同 RSS、零丢包条件下找回约 61 ms 的完整任务时间，下一次应核查接收队列服务延迟和四条 lane 各自的尾段，取得可证伪证据后才改变出队设置。正式 100G 验收需目标专线的吞吐与错误计数、可持续的真实存储读写及同步提交、以及目标安全模式下的长任务和恢复结果。R770 的 TCP/tmpfs 实验不覆盖这些现场条件。
