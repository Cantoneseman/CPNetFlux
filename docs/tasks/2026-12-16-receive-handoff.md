# CPNetFlux V3 大文件直收的 NUMA 线程交接

2026-12-16。输入 `8c672266f6af0455d21f327c179df96f28a7c45f`，第一阶段实测 `f86961f4acd6991fd57ca853bfcd44c74346d1a0`，安装版实测 `d904420e0a542a0718a3d0c2213cf98e98e47f00`。R1、R2 分别为 R770-1、R770-2。吞吐取完整下载进程的有效 Gbps。普通组关闭阶段计时和节点窗口。

[完整配对](../experiments/2026-12-16-receive-handoff/matched.md) · [分批结果](../experiments/2026-12-16-receive-handoff/results.md) · [逐笔指标](../experiments/2026-12-16-receive-handoff/samples.csv) · [诊断窗口](../experiments/2026-12-16-receive-handoff/ticks.csv) · [版本、源摘要及环境](../experiments/2026-12-16-receive-handoff/evidence.json)

## 安装版结果

**双节点 R2 收 16 GiB 单文件的中位用时从 5.64 秒缩短至 3.23 秒。** 以下均为 `d904420e0` 两端同版本。off 显式恢复原直收，auto 为安装版无性能参数运行。每一个入选配对中的源文件均相同。吞吐为各自的中位数，配对变化按每一对的速度比减一后取中位数。

|方向|单文件|有效对数|off → auto Gbps|配对变化|接收进程内核 CPU 核秒/GiB|实际策略|
|---|---|---:|---:|---:|---:|---|
|R1 → R2|8 GiB|5|25.52 → 42.36|+69.7%|2.47 → 1.41|交接 40 GiB|
|R1 → R2|16 GiB|5|24.38 → 42.50|+70.8%|2.62 → 1.40|交接 80 GiB|
|R2 → R1|8 GiB|2|55.15 → 55.24|+0.2%|1.07 → 1.05|均为原直收|
|R2 → R1|16 GiB|2|56.23 → 55.69|−0.9%|1.06 → 1.06|均为原直收|

- R2 十对全胜。8 GiB 的 auto 范围 32.79–45.67，16 GiB 为 38.56–47.12 Gbps。实测只覆盖区间两端，两台机器的拓扑也不同。无法推断中间尺寸、更多 NUMA 节点或其他机器一定有同样提升。R1、1 GiB 以及 8 × 2 GiB 的 auto 交接字节全部为零。1 GiB 与多文件只做选择核验，各方向各一对，波动不计作优化收益。
- 网络仍有代价。R2 收 8 GiB 的五对合计重传 37 → 259 段，缺缓冲 0 → 181。16 GiB 合计重传 56 → 1604 段，重传字节 52508 → 2199792，缺缓冲 0 → 1382，其中两次分别增加 714 和 668。启用后 16 GiB 的聚合重传字节约占有效数据 0.0026%。安装版另有一对因 R2 的系统换出计数增加 75 页而剔除。证据不支持持续无损或跑满 100 Gbps。
- 七个批次共 102 次下载、1256 GiB、228 个文件，全部通过独立 SHA-256。逐笔检查 92 次合格，剔除不完整配对后为 45 对，其中安装版普通 18 对、显式普通 22 对、非 perf 诊断 3 对、perf 2 对。原始记录保留。临时数据和监听器由每批脚本自行回收。所有快照相同，未改主机设置。
- 下一步对同一 16 GiB 文件用接收进程内计时与 TCP_INFO 对齐缺页、接收停顿和重传时间。先查有无过长的接收间隔，再比较更短的工作交接检查间隔和更少的候选线程。保持普通下载墙钟、校验和两方向对照，单列缺缓冲和重传。性能提升和网络代价分别验收。

## 选择接收路径的依据

[四工具基线](2026-12-16-scale-four.md)中，CP 接收同一份 16 GiB 数据时，R2 单文件仅 24.30 Gbps，拆成八文件约 41 Gbps。R1 是 56.40 和 81.94 Gbps。R2 允许两个 NUMA 节点，R1 只允许一个。此前 [perf 栈](2026-12-16-receive-hotspots.md)显示 R2 收 8 GiB 单文件时，84.74% 周期样本含缺页或 shmem，31.31% 含特定页缓存锁慢路径，八文件后者只有 0.02%。调用栈有重叠。此前[复用线程](2026-12-16-receive-pool.md)不能保证执行时仍在同一节点。

本轮假设为同一文件的并发首次写入分散在两个节点上时，跨节点共享元数据的成本较高。实验让接收任务主动寻找同节点的空闲线程。维持 TCP 并发、文件布局、校验和写入语义。验收看双向 8、16 GiB 单文件和同总量八文件，另看每 GiB 接收 CPU 时间、重传及缺缓冲。排除绑核、内存绑定、预分配、网卡修改、限速、磁盘持久化及原生 verbs。

## 实现边界

- 第一阶段在接收端设置 `CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE=handoff`，调用安装版 `cpnetflux download`。清除该变量即可走原选择逻辑。自动 V3 TCP 下载对已打开的目标文件检查 tmpfs、可并行直收、CRC32C 等条件，交接只允许全新范围下载、单文件 64 MiB 至 16 GiB 且最多 8 通道。续传及不合格文件沿用原处理。其他实验模式保留 8 GiB 上限。
- `include/cpnetflux/core/io/receive_handoff.h` 为每次传输按需建立通道数三倍的工作线程，8 路时 24 个候选、最多 8 个并行接收者。启动时以线程数量最多的节点为首选。先挑最近观察到在首选节点的空闲线程，无需等特定 CPU。允许 Linux 继续调度线程。
- `src/core/io/persistent_tree_transfer.cpp` 中，原通道保留 V3 租约，等待当前线程交还独占执行权。同一 socket 只由一个线程读取。在至少 4 MiB 完整校验帧后检查执行节点，偏离时将下一帧交给另一空闲线程，延续原位置、原映射与校验状态，维持 readv 直接接收，无额外载荷复制。连续第三次偏离时本范围不再交接，回到首选节点后清零连续计数，节点未知即停止尝试。超时、异常和接收错误传回原通道。
- `include/cpnetflux/config/tmpfs_receive_mode.h`、`src/apps/download_cli.cpp` 提供开关。`include/cpnetflux/core/io/persistent_tree_transfer.h`、`src/core/io/tree_transfer_client.cpp` 记录实际接收字节。诊断时汇总各次线程 CPU 时间和等待时间，记录最后一个线程 ID、首选节点和交接次数。节点按完成帧时的 CPU 记账，不能据此推断物理内存页归属。扩展 50 ms 诊断至 16 GiB，每范围最多 128 个非空时间段。

## 第一阶段采用依据

实测 `f86961f4a`。cp 为无环境开关原直收，handoff 为显式实验。关闭阶段计时的完整配对如下。每列速度为各自中位数。配对变化先算每一对的速率变化，再取中位数，因此可能与两列中位数的比值不同。

|文件 × GiB|方向|cp Gbps|handoff Gbps|配对变化|胜/对|
|---|---|---:|---:|---:|---:|
|1 × 8|R1 → R2|23.16|42.37|+81.8%|4/4|
|1 × 16|R1 → R2|22.99|42.45|+86.5%|5/5|
|8 × 2|R1 → R2|44.01|56.49|+6.9%|2/3|
|1 × 8|R2 → R1|54.95|55.94|−0.2%|2/4|
|1 × 16|R2 → R1|58.41|56.49|−3.3%|0/3|
|8 × 2|R2 → R1|80.88|80.14|+0.3%|2/3|

R2 收 16 GiB 时客户端每 GiB 内核 CPU 从 2.79 降至 1.42 核秒。5 对中的 TCP 重传段合计从 35 增至 317，接收缺缓冲计数从 5 增至 101。R1 收 8 文件交接路径缺缓冲累计 23768，对照 2199。禁止从提速直接推断无损。额外流量导致 4 对 16 GiB 退出统计，保留全量记录。第一次独立复测颠倒了每组的起始顺序，首轮单文件和复测都支持在 R2 试用。

[独立进程采样](../experiments/2026-12-16-receive-handoff/profiles.csv)用 perf record -F 799 -e cycles:pp -g 跟随接收进程，执行客户端前降回 Su。两组 16 GiB 单文件中，`native_queued_spin_lock_slowpath` 归于 `shmem_add_to_page_cache` 的样本比例分别从 33.36% 到 4.18%、33.54% 到 7.08%。轻微缺页仍约 422 万次。较少执行节点上的字节比例从 42.87%、50.00% 降至 0.12%、0.11%，各交接 9 次。支持减少同文件页缓存竞争的解释。无法拆分线程池、初始位置与后续交接各自的贡献。采样改变性能，周期占比不能视为墙钟节省。八文件采样有物理层计数增量，整对剔除。1 GiB 和 8 GiB 的早期窗口诊断也单列。

## 安装版选择与复核

实测代码及远端回读 `d904420e0a542a0718a3d0c2213cf98e98e47f00`。在 `include/cpnetflux/config/tree_transfer_options.h` 区分 CLI 默认和显式禁用。自动选择只在全新 CLI 单文件、8 至 16 GiB、8 通道、单链路、兼容自动 TCP 直收、无其他写入或调度覆盖时考虑。实际文件描述符确认 tmpfs 后，只查询允许的内存节点以及当前执行节点。允许多个节点且当前节点可用才尝试。拓扑缺失、启动线程失败或分配失败在读载荷前退回原直收，每次传输只尝试一次。传输开始后的错误仍中止本次任务。单节点、多文件、恢复、其他大小走原有路径。该策略与服务器型号无关。

普通安装命令无需增加配置。`automatic_tmpfs_handoff_enabled` 表示允许自动选择，实际执行以 `handoff_readv_bytes` 为准。`tmpfs_write_requested` 记录显式实验请求，自动策略不会冒充实验请求。设置 `CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE=off` 可恢复原路径。未部署到系统目录或更新既有服务。

## 实验及验收命令

- 两版均在 R1 提交推送，GitHub 分支 `codex/V3-GRIDFTP-OPTIMIZED-RERUN-01` 回读与 R2 同步均匹配。Ninja RelWithDebInfo，构建配置和两端安装清单在 evidence.json。R1、R2 各自两版分别通过 321/321 和 322/322 项相关 CTest。测试覆盖 `tests/unit/mapped_file_window_test.cpp` 的并发独占、偏离上限、截止、异常、容量、自动选择失败与范围边界，`tools/test/run_cpnetflux_automatic_download.py` 的失败不发布、续传和非对齐尾帧。实际安装复核自动启用和禁用两条路径。
- 地址显式绑定 192.168.100.1 和 192.168.100.2，经 eno17095np0 TCP，自动 8 通道、256 KiB 帧、CRC32C，明文无压缩。现有 /dev/shm 到 /dev/shm，每轮从新目标文件开始。完整下载进程包括建连、线程、校验与发布，源生成、独立 SHA-256 和清理单列。源和目标检查文件名、长度、逐文件 SHA-256。两端 MTU 1500、收发环 1024、组合队列 32 / 63。本轮未修改网络，快照相同不能证明出厂值。
- 每轮检查两端路由和配置、数据连接配对、接收与确认字节、接口字节、交换及物理错误。任一侧不合格则剔除整对。重传及接收缺缓冲计数保留。共享主机上的其他 CPU 活动不可完全隔离。批次按负载分组，组内交替顺序，样本数有限。配对表对同一批、负载、方向、序号两种策略的源摘要及树校验值交叉核对。独立 perf 统计只取相同两臂有效的配对。

在 R1 项目根运行脚本，要求 Python 3.11+ 且不开 -O。R1 汇总原始记录，两端均在相同 D 路径保留安装件，已完成批次不得覆盖。重新传输需要两端对应固定提交与安装清单，按批次使用全新名称并保留 stock 前缀和 nodes 后缀语义。以下分析命令只读原始数据，重建 D/audit。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-16-receive-handoff
E=docs/experiments/2026-12-16-receive-handoff
export CPNETFLUX_RX_ARTIFACTS="$D"
python3 -B "$E/analyze.py" trial-nodes stock stock-repeat perfcycles-nodes stock-install stock-install-nodes stock-confirm-nodes
python3 -B "$E/match.py" "$D/audit"
python3 -B "$E/profiles.py" "$D"
# 原始进程采样解码，仅需在没有已提取统计时运行
# python3 -B docs/experiments/2026-12-16-receive-hotspots/collect.py perfcycles-nodes
```

两端从各自对应提交配置、编译并安装至独立目录。执行相关单测并在安装后核对 build-info 的源提交和四项 SHA-256。复现实验时使用存档的脚本，以下为原批次参数。

```bash
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j 16 --target cpnetflux cpnetflux-server cpnetflux-client cpnetflux-file-server cpnetflux-file-client cpnetflux-file-download-client cpnetflux-tree-upload-client cpnetflux-tree-download-client cpnetflux-auth-probe cpnetflux-gridftp-server cpnetflux_unit_tests cpnetflux_mapped_download_fault_shim cpnetflux_framed_socket_tests cpnetflux-v3-memory-bench
ctest --test-dir build -j 6 --output-on-failure -R 'range_observability|BoundedPayloadPipeline|TransferStages|ReadyIoExecutor|ReceiveLocality|TreeHash|summary_path|MappedFileWindow|TmpfsPagePipeline|StripedDownload|SessionRecordLookup|DownloadManifest|DownloadSession|PersistentSessionTest|AutomaticDownload|automatic_download|direct_receive_smoke|mapped_download|mapped_profile|interrupted_resume|RangeCheckpointBatchTest|PersistentMappedRangeTest|PersistentRangeWriteTest|range_checkpoint_batch_smoke|v3_memory_smoke|DynamicFileQueueTest|TreeTransferOptionsTest|FramedDataSocketTest'
v=$(git rev-parse --short=9 HEAD)
cmake --install build --prefix "$D/$v"
(cd "$D/$v" && sha256sum bin/cpnetflux{,-gridftp-server,-tree-download-client} share/cpnetflux/build-info.json)
{ git rev-parse HEAD
  grep -E 'CPNETFLUX_.*:BOOL|^CMAKE_BUILD_TYPE|^CMAKE_GENERATOR:' build/CMakeCache.txt
  (cd "$D/$v" && sha256sum bin/cpnetflux{,-gridftp-server,-tree-download-client} share/cpnetflux/build-info.json)
} > "$D/$v.id"
# R1 核对两机清单，命令仅在对应提交和全新实验目录执行。提前将存档的 reproduce.py 放到 D 下
ssh -n r770-2 "cat $D/$v.id" | cmp "$D/$v.id" -
export CPNETFLUX_RX_VERSION=f86961f4a
python3 -Bu "$D/reproduce.py" trial-nodes one:2:cp,handoff large:1:cp,handoff
python3 -Bu "$D/reproduce.py" stock double:3:cp,handoff large:2:cp,handoff wide:2:cp,handoff
python3 -Bu "$D/reproduce.py" stock-repeat double:3:handoff,cp wide:1:handoff,cp large:2:handoff,cp
python3 -Bu "$D/reproduce.py" perfcycles-nodes double:2:cp,handoff wide:1:handoff,cp
export CPNETFLUX_RX_VERSION=d904420e0
python3 -Bu "$D/reproduce.py" stock-install double:2:auto,off large:2:off,auto wide:1:auto,off one:1:off,auto
python3 -Bu "$D/reproduce.py" stock-install-nodes large:1:auto,off double:2:off,auto
python3 -Bu "$D/reproduce.py" stock-confirm-nodes double:2:auto,off large:2:off,auto
```
