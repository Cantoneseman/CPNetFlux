# R770 5 GiB 大文件性能与星光受管单流验收

## 结果与版本

共享发送额度完成了实现、单测和双向各五对 5 GiB A/B，性能门拒收。每流 pacing 与 buffered inline mmap 继续作为当前明文对照。受管单流完成双端发起的上传和下载，各一次 5 GiB。四次均通过任务与逐 socket 网络门，补验确认了资源清理。当前无可交付的双向 40 Gbps 版本。大于 5 GiB 稳态、通用四流 TLS 30 Gbps 与受管多流仍待验。

| 阶段 | 固定输入或双端运行提交 | 证据子目录 |
| --- | --- | --- |
| R1 和 R2 接手时 | R1 `2b5d852e1d2e29577eb18eceed282ac309c239a0`，R2 `285ee98062b40b0705a33c5e25536ff902094e6f` | 各运行的 preflight 和 matching-builds |
| 双向基线与首轮诊断 | `ea379162d3b7385d8bdf1e59175719a7ecee01f7` | `2026-12-07-r770-large-file-headroom-01` |
| 完整三组诊断 | `70ef458f2a3f24a4d00aa35461453bce52e6f6a5` | `2026-12-07-r770-large-file-headroom-02` |
| 共享额度与对照 | `7d9565f3d906b239dadb42c3d307901afacdffcf` | `2026-12-07-r770-large-file-headroom-ab` |
| 受管 runner 初次 | `07505a0a075a663903923bcdc4e10c80e407a8be` | `2026-12-07-r770-large-file-headroom-mtls` |
| 受管实际传输 | `19c9e23e4a18fa0432574e26f7fcfdf3c326e97f` | `2026-12-07-r770-large-file-headroom-mtls-02` |
| 受管清理补验与 R2 本机验证 | `018b5dc3cab85741e7ed539854760ee0a882360c` | `2026-12-07-r770-large-file-headroom-mtls-02`、`2026-12-07-r770-large-file-headroom-r2-local` |

证据位于双端 `/home/Su/experiments/CPNetFlux/`，统筹收据、双 socket 原始事件与阶段 JSON 在 R1，相应服务与客户端原始日志在实际执行端。各提交均推送至 `origin/codex/V3-GRIDFTP-OPTIMIZED-RERUN-01` 并回读。两端同提交、RelWithDebInfo/Ninja、启用 TLS、RDMA 编译支持、ISA-L、io_uring。互传显式绑定 192.168.100.1/2，经 eno17095np0 的 TCP。RX/TX ring 1024/1024。生产 2121 的 PID、启动时间、路由及 NIC 标识通过复核。受保护的两份 worker-state 文档仍在 R1。

A/B 和受管阶段实测二进制 SHA-256 双端一致。

| 二进制 | SHA-256 |
| --- | --- |
| cpnetflux-gridftp-server | `4b14c105ad69058b98cc276060e6dc9a473013116f2eee83655e568f924867ed` |
| cpnetflux-tree-download-client | `ead89a11f5ba154a672d482818f4de6f2a542a1b8b44779486c063764923f1dd` |
| cpnetflux-tree-upload-client | `d89c6f87284f37795a1c8145b0bd3de191a494aec76d23e2caf8cc1fceb89f9d` |

## 接收侧诊断

明文双向 5 GiB 单次基线 R1 → R2 为 20.203 Gbps、R2 → R1 为 34.768 Gbps，均通过。前向接收 CPU 1.506 s/GiB，反向 0.816 s/GiB。文件任务使用 V3 四 TCP 流、256 KiB DATA、1 MiB SO_RCVBUF 请求、每流 1.5 GB/s、CRC32C、1 MiB chunk、每 16 块 checkpoint、tmpfs、压缩关闭，每个 fresh 目标重新建立。首轮 raw 短诊断在 0.300 s 内实收 1.801 GB，47.995 Gbps，门通过。首轮驻留组在 DATA 前失败。64 MiB 探针证实 tmpfs 预分配后 mincore 返回 0 页，实际逐页写后返回 16,384 页。补测以实际事务 inode 逐页写入并核验最终发布文件的设备号、inode 和内容。

| R2 → R1 | 实收或任务吞吐 | 接收 CPU s/GiB | 接收 minor faults | 接收进程峰值 RSS KiB | R1 OOB/missed 各自增量 | R2 实验 socket 重传 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| raw TCP | 47.994 Gbps | 0.415 | 597 | 24,844 | +194 | +194 |
| 冷目标 V3 独立 profile | 38.247 Gbps | 0.810 | 1,328,373 | 266,764 | +47 | +48 |
| 驻留目标 V3 独立 profile | 12.771 Gbps | 1.179 | 2,633,294 | 251,920 | 0 | 0 |

raw 5,400,952,832 字节 / 0.900275 s，按 iperf3 DATA 接收区间计算，单流目标 12 Gbps。冷/驻留都完成 V3 终态、独立 SHA 与 5,120 个 CRC32C checkpoint；速率按 5 GiB / 客户端进程 wall 计算。raw 和冷样本因网络门拒收。三组实际四元组与两端逐 socket 字节、重传、时间戳保存在 run JSON、NETLINK_SOCK_DIAG watch JSONL 和 iperf 区间收据。R1 RSS 队列按 raw 30/17/4/3、冷 31/1/15/24、驻留 16/4/29/1 分布，每组四个不同队列，组内流量均衡，队列 ID 随连接变化。raw 队列分别约 937k 包，V3 分别约 928–932k 包。实际采样间隔通常约 43–54 ms，应以时间戳为准，能量出高负载窗口。raw 发送短窗最高约 49.27 Gbps，冷约 43.64 Gbps，驻留约 45.39 Gbps。微秒级包到达、丢包与哪个瞬时突发的因果仍未测定。

驻留准备 `2.212087 s`，含预分配 0.863482 s 和逐页触写 1.348605 s。mincore 证实 1,310,720 页全部驻留。冷和驻留映射复制仍各记 1,310,720 次 minor faults，说明 DATA 阶段建立了新映射的 PTE。剔除准备时间后的诊断进程 wall 为约 1.151 s，冷为 1.123 s。发送端从首个到最后一个 DATA admission 的窗口分别为冷 1.1074 s、驻留 1.1313 s。驻留让接收 physical mapped write 的累计 CPU 从 2.829 s 降至 2.086 s，socket read CPU 从 0.824 s 升到 1.143 s，CRC 从 0.098 s 到 0.126 s。发送端 lane CPU 之和为 2.454/2.688 s，生产者 CPU 之和为 2.042/2.133 s。CPU 汇总跨线程，可重叠。sender 分项 CPU 字段在本次服务结构化日志为空，未将零填作结果。进程峰值 RSS 与 host 资源水位独立记录，RSS 不包括全部 tmpfs 后备页。perf_event_paranoid 为 4，perf 未取得硬件调用图。

## 共享额度 A/B

`SenderPacer::TaskBudget` 由任务的 DynamicFileQueue 持有，四 lane 共享，按 6 GB/s 名义上限推进单一发放时钟。单次额度最多 262,212 字节，延迟或空闲不积攒额度。等待与 socket 写都在锁外，等待期间检查取消。与默认相比，任务级候选取消了单流独立限速，忙流可以使用其他 lane 空出的发送额度。仍以原路径传播阻塞、失败和 deadline。该机制限制应用层发放，与内核在 socket 写后组包和实际线速的时序是不同观测层。应用发放收据验证四 lane 覆盖恰好 20,480 帧及头、CRC 字节。

表中为完整任务 Gbps，括号内是接收端 OOB/missed 各自增量、双端合计实验 socket 重传段数。通过样本均为 (0, 0)。每组 5 GiB，交错顺序 AB、BA、AB、BA、AB。所有 20 次传输完成 SHA、V3 终态和 5,120 个 checkpoint 校验。

| 方向 | 对次 | 每流基线 Gbps (OOB, 重传) | 共享额度 Gbps (OOB, 重传) |
| --- | ---: | --- | --- |
| R1 → R2 | 1 | 20.928 (0, 1) | 19.852 (0, 0) |
| R1 → R2 | 2 | 20.719 (0, 0) | 19.521 (0, 0) |
| R1 → R2 | 3 | 19.908 (0, 1) | 20.049 (0, 0) |
| R1 → R2 | 4 | 19.782 (0, 4) | 18.832 (0, 4) |
| R1 → R2 | 5 | 19.164 (0, 0) | 21.085 (25, 26) |
| R2 → R1 | 1 | 39.517 (180, 182) | 37.028 (0, 1) |
| R2 → R1 | 2 | 37.525 (125, 126) | 36.725 (93, 93) |
| R2 → R1 | 3 | 37.522 (0, 0) | 36.307 (1,982, 1,983) |
| R2 → R1 | 4 | 35.290 (0, 1) | 33.893 (0, 0) |
| R2 → R1 | 5 | 37.861 (617, 618) | 35.376 (0, 1) |

含拒收样本的描述性中位数与样本 CV，前向每流 19.908 Gbps / 3.59%、共享 19.852 / 4.14%，反向每流 37.525 / 4.01%、共享 36.307 / 3.53%。前向只有第 2 对两臂同时通过，候选下降 5.79%。反向无有效整对，候选仅 33.893 Gbps 的单次样本通过。受污染的中位数仅用于定位。前向接收 CPU 中位 1.543/1.525 s/GiB，反向 0.805/0.823 s/GiB，分别为每流与共享。前向共享使四 lane 平均 pacing 等待从约 0.27–0.34 s 降至 0.07–0.10 s，DATA admission 总跨度仍约 2.0–2.3 s。反向最差样本有两条 DATA 流共用队列 25，两条流都发生重传。raw 四个队列各异时也触发 OOB，队列碰撞是风险之一。主机级 TCP 重传独立记账，判定使用实际实验 socket。A/B 全部拒收项和清理留存在对应样本及 postflight。

## 星光受管单流 mTLS

沿用 site agent 站点卡确认与 runtime 命令、一次授权别名绑定、双端显式直连 bind。分别使用独立导入的双证书、控制和数据 mTLS、一个 V3 DATA socket。传输对端使用各自的 inbox/results 授权根，客户端显式绑定，默认 DATA 65,532 字节、CRC32C。该产品基线仍走目前单流收发和提交策略。计时包括 site transfer 进程启动到退出，配对、源数据生成及独立 SHA 在计时外。下面每行一份样本。

| 发起端 | 操作 | 数据方向 | 完整任务 s | Gbps |
| --- | --- | --- | ---: | ---: |
| R1 | 上传 | R1 → R2 | 4.740 | 9.060 |
| R1 | 下载 | R2 → R1 | 3.489 | 12.310 |
| R2 | 上传 | R2 → R1 | 3.373 | 12.732 |
| R2 | 下载 | R1 → R2 | 3.608 | 11.903 |

四次均为 5 GiB、双 TLS verified、独立 SHA 一致、5,120 个已提交 CRC32C chunk。接口错误、OOB/missed、实验 socket 重传和 swap 增量均为零。主机级 TCP 重传计数每端增加 0–3。第一轮 runner 把签名卡的外层当成了站点对象，报告四次 DATA 前失败；从可信导入回执取 site ID 后完成全部四次。实际运行后的自动清理漏掉了同目录下的下载树 manifest。清理修复只匹配本轮文件名、校验所有权和文件类型，补验在两端删除了数据、凭据及专用监听，原始失败后置收据和补验收据均保留。生产监听身份与运行前相同。

## 剩余限制和验收顺序

1. 当前 45–50 Gbps 的可重复性首先受接收队列丢包约束，原始 TCP 的 48 Gbps、194 次 OOB 和 194 次同方向 socket 重传已复现，本轮采用零新增网络门。软件另有方向差异，前向 pacing 等待降低后传输速率依然约 20 Gbps。R2 有两个 NUMA 节点、NIC 在节点 0，R1 为单 NUMA。R2 进一步用四 worker/256 KiB/1 GiB 的本机 MappedFileWindow 微基准，在两 NUMA CPU 集各跑三次，cold CPU 中位 0.684/0.676 s，warm 0.229/0.231 s，两侧 cold 各 262,144 minor faults，warm 均为 0。两组均通过读回与清理。只测本机首次分配和同映射覆写，仍需拆解 R2 的实际 lane、softirq 和 socket 等待。后续以同一组 socket/receiver 线程关联 IRQ、调度和接收窗口，定位前向约两秒中的等待；采集周期需达到可观测帧级突发的分辨率。可先用进程级亲和性和已有默认配置验证，系统 NIC、路由和内核变更由现场单独决策。
2. 用保留的每流 pacing 重建双向 5 GiB 无损对照。网络环境准入后才重复候选矩阵。通过双向 40 Gbps 之后，用容量预检后的大于 5 GiB 稳态任务，持续记录 TCP 重传、接收队列丢包、server/client CPU、峰值内存及尾段完成时间。共享额度以 opt-in 留档，缺少正收益和干净反向整对。
3. 下一次先用固定通用四流 control+data TLS 做 30 Gbps 验收。历史 security-14 的 token 明文 34.221、控制和数据 TLS 27.621 Gbps 使用了带容差的另一轮验收口径。受管四流需同时更新客户端 `tree_transfer_options.cpp` 单 lane guard 与服务端 site binding 批次管理。逐 lane 应校验 control 和 data 的站点身份及同任务授权，绑定方向、别名解析根、grant revision 和 lane，阻止串 lane 和 replay。恢复同一任务时继续校验已验证 chunk 和授权变更。通过拒绝用例、断连恢复、星光现有测试和同配置受管 A/B 后，才能用受管基线计算收益。
4. 实际专线验收先确认两个站点的传输节点和直连路径，记录方向 RTT、MTU、NIC/PCIe/NUMA、专线调度和端口 ACL，测 TCP BDP 并核对接收窗口、并发流与带宽。两端分别测源文件系统持续读、目标持续写和发布/持久化成本，并建立 12.5 GB/s 的 100GbE 原始字节预算。现场可以先验 40、再验 70、再以至少 60 秒稳态验证接近线速。若以 95 Gbps 应用有效吞吐为暂定目标，纯数据至少 712.5 GB，需两端准备相应空间和独立清理窗口。完整任务从建连计至发布与要求的持久化并单列稳态数据速率，带宽证明应记录以太网与 TLS 开销、独立 SHA、恢复、链路错误和资源门。最后再验证多节点、多 100G 成员的 1 Tbps 聚合。tmpfs 数据仅作端机或软件验收。场地的真实文件系统、持久化要求、可用容量、100G 端点及专线观测权限待确认。

## 复现

- `cmake --build build -j 8`，双端执行。R1 候选相关 CTest 25/25，站点/星光 3/3，runner 单测 38/38，三组脚本 Python 编译通过。首次调用 runner 单测使用了不存在的路径，改为 `python3 -B tools/perf/test_r770_annual_optimized_runner.py` 后通过。诊断修复 CTest 9/9。
- `python3 -B tools/perf/run_r770_large_file_headroom.py run <完整匹配提交>`，headroom-02 诊断。初次矩阵使用 `CPNETFLUX_HEADROOM_RUN=2026-12-07-r770-large-file-headroom-01`，A/B 使用 `CPNETFLUX_HEADROOM_RUN=2026-12-07-r770-large-file-headroom-ab`。已有证据目录受独占检查保护，后续运行需新的有审计的 run ID。
- `python3 -B tools/perf/run_r770_managed_large_file.py run <完整匹配提交>`，补验以 `node managed-clean`、`node identity` 在两端运行。原始统计从 `*.watch.jsonl`、`*.summary.json`、`*.service.log` 和 `*.client.log` 复核。
- 本机验证用 `taskset -c 8,10,12,14` 或 `taskset -c 9,11,13,15` 运行 `build/cpnetflux-mapped-cost-bench --directory <mktemp 创建的 /dev/shm 目录> --bytes 1073741824 --workers 4 --frame-bytes 262144 --profile off`。
