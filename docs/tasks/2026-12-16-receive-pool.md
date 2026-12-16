# CPNetFlux V3 持久接收线程池和跨通道时间窗口

2026-12-16。输入 a41596822b811a54df591efccfc1c3cc0abdd7a9，实测 [a9b131ee6af713ef164ad8260ca2b4b5bac61b62](https://github.com/Cantoneseman/CPNetFlux/commit/a9b131ee6af713ef164ad8260ca2b4b5bac61b62)。R770-1 单根开发，R770-2 同步验收。开始前在 R1 实验目录 scope.md 记录范围、文件、非目标和验收条件。沿用[研究基线](../RESEARCH_BASELINE.md)和[上一阶段独立线程直收](2026-12-16-receive-worker.md)的限制。

## 决策

**默认继续由通道线程直接接收。** 复用线程能减少八文件路径的线程创建，在 R1 接收时挽回上一版大部分损失。R2 接收方向波动大，线程池相对每分区新建线程的配对中位变化为单文件 −23.9%、八文件 −15.6%。增加工作线程的收益仍需验证。当前没有稳定跑满 100 Gbps。

普通安装版关闭阶段计时，三种策略均使用同一版本，cp 表示无实验开关的原始直收，worker 为每个分区新建线程，pool 为共享接收池。每格取五次进程有效 Gbps 中位，配对变化先逐轮求速度比，再取中位。R1 与 R2 分别表示 R770-1 和 R770-2。

|方向|负载|cp|worker|pool|pool 相对 cp|pool 胜 cp|
|---|---|---:|---:|---:|---:|---:|
|R1 → R2|1 × 8 GiB|24.96|32.11|29.74|+1.5%|3/5|
|R2 → R1|1 × 8 GiB|54.80|55.04|55.36|+1.3%|3/5|
|R1 → R2|8 × 1 GiB|46.27|55.42|48.52|+11.1%|4/5|
|R2 → R1|8 × 1 GiB|77.18|70.94|76.91|+0.4%|3/5|

- R1 接收八文件，pool 相对 worker 五轮全胜，配对中位 +11.4%。每 GiB 接收进程内核秒从 0.83 降至 0.76，主动上下文切换从 7,199 降至 5,822，接收缺缓冲次数中位从 1,054 降到 688，仍有重传。相对 cp 的优势很小。R1 收单文件，pool 比 worker 五次全胜，变化中位仅 +0.7%。
- R2 接收单文件，cp 在 21.46–47.88 Gbps 间变化，pool 为 22.80–37.83。两个中位数的比值无法体现配对波动。R2 接收八文件，pool 对 cp 首批三组变化中位 +26.9%，调换顺序的第二批两组为 −8.8%。五组合并后，重传段中位从 3 升至 96，缺缓冲次数从 0 升至 96。不能据此把线程池自动设为优选。
- 策略顺序按批次、方向和轮次轮换。链路与其他项目共享，使用前等待空闲并审计传输期间链路。不同轮次之间可能有较长间隔，未控制所有主机负载。从[分批结果](../experiments/2026-12-16-receive-pool/results.md)与[配对表](../experiments/2026-12-16-receive-pool/matched.md)可回溯以上波动。

## 实现和验收

1. 在 src/apps/download_cli.cpp 和 include/cpnetflux/config/tmpfs_receive_mode.h 增加显式选项 `CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE=pool`。沿用新建自动下载、真实 tmpfs 文件描述符、64 MiB 至 8 GiB、明文 TCP、CRC32C 和独立范围写的限制。恢复和不合格文件保留原路。
2. src/core/io/persistent_tree_transfer.cpp 与对应头文件按传输上下文延迟构造 ReadyIoExecutor 的独立实例。线程数和未完成任务上限均等于通道数。每条通道一次只提交一个分区，持有套接字和 V3 租约的独占权，等工作结束才继续。与写池隔离，线程池销毁时等待退出。继承任务期限和 readv 文件映射，未增加中间载荷复制。src/core/io/tree_transfer_client.cpp 汇总真实 pool 字节，本轮累计 224 GiB。
3. 启用阶段计时并设置 `CPNETFLUX_TMPFS_WINDOWS=1` 时，各通道采用同一传输上下文的单调时钟起点，将完成帧按 50 ms 分段，每分区至多 128 个非空时间段，溢出显式标记且不纳入诊断。保留 64 MiB 进度记录，用于核对分节点字节。节点采样在帧完成时执行，未侦测文件页的物理位置。普通计时不采集窗口。
4. tests/unit/transfer_stages_test.cpp 覆盖多轮并发独占和线程复用，tools/test/run_cpnetflux_automatic_download.py 覆盖 mmap 失败未发布、恢复、非整帧尾部、SHA-256、线程上界、时钟顺序和字节一致性。两端各 319 项 CTest 全通过。有效诊断中，单文件 16 个范围由 8 个池线程完成，八文件 128 个范围也只用了 8 个池线程。后者 worker 使用 128 个线程 ID。八文件的 pool 跨任务累计排队为 1.859 / 1.590 毫秒。它不含建池和数据处理时间，不可直接当作进程耗时节省。

## 调度信号

有效 22 次阶段诊断共 842 个时间段，进程吞吐与普通计时分列。剔除每次首尾可能不完整的区间后，按时间段分别取两个节点中完成字节较少的一侧，求和再除以区间总字节。R2 接收 8 GiB 单文件的 11 次诊断中，该比例与吞吐 Pearson 相关系数为 −0.955。此为同一时段的观察，含不同策略，无法直接认定因果。

[下一窗口预测](../experiments/2026-12-16-receive-pool/signal.md)使用 phase 批次 5 次有效 R2 单文件下载的 230 对相邻窗口拟合线性模型，用后续 confirm-nodes 批次 6 次下载的 292 对相邻窗口评价。要求当前区间八通道均有进度，下一段不强求满通道。每次下载先算平均绝对误差，再对六次下载等权平均。沿用当前速率为 1.049 Gbps，速率线性模型为 1.0318，单独用节点比例为 2.570，二者一起为 1.0324。增加节点特征仅在两次降低误差。相邻窗口有自相关，分析属探索性，未在线切换策略，不能推断切换本身的收益。保留 NUMA 观测用于诊断。

## 复验与交接

共 84 次传输，672 GiB，336 个目标文件独立 SHA-256 全通过。phase 批次一次出现系统换出，另一次捕获额外连接，均保留记录并排除。有效 82 次，656 GiB。60 次普通计时全部入选，共 480 GiB。新建普通 /dev/shm 目标，逻辑字节乘八除以客户端进程的完整墙钟秒数，含连接、线程、页面准备、CRC32C、检查点和最终发布。数据生成和独立 SHA-256 位于计时外。

两端 V3 明文 TCP 通过 RDMA 网卡直连，显式绑定 192.168.100.1 与 192.168.100.2，路由 eno17095np0，MTU 1500。自动 8 通道、256 KiB 逻辑帧，关闭压缩，未设应用限速。未改网络、绑核、挂载或内存策略。路由、队列、Ring、RSS 表、卸载、所列 TCP 参数等在各批起止一致，无法证明历史配置未经调整。每轮核验 TCP 连接和字节、接口计数、换出及物理错误。重传和接收缺缓冲均保留。未测 TLS、磁盘、原生 verbs、外部 GridFTP 或长期稳定性。

原始记录在两端 `/home/Su/experiments/CPNetFlux/2026-12-16-receive-pool`。精简[数据、脚本与安装证据](../experiments/2026-12-16-receive-pool/)已逐字节复核。推送回读 a9b131ee6af713ef164ad8260ca2b4b5bac61b62。两端同配置安装的 cpnetflux SHA-256 为 `8126476d2c4269cba655f92c29cd668ea7d642869cbb17898d9d12c8944a8633`。以下为复验命令。重测使用新目录和相同代码提交，两机分别构建、安装和测试，R1 核对版本与哈希后运行文档提交所附脚本。仅复核已有数据可运行最后三条命令。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-16-receive-pool
E=docs/experiments/2026-12-16-receive-pool
v=a9b131ee6
export CPNETFLUX_RX_ARTIFACTS="$D" CPNETFLUX_RX_VERSION="$v"
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j 16 --target cpnetflux cpnetflux-server cpnetflux-client cpnetflux-file-server cpnetflux-file-client cpnetflux-file-download-client cpnetflux-tree-upload-client cpnetflux-tree-download-client cpnetflux-auth-probe cpnetflux-gridftp-server cpnetflux_unit_tests cpnetflux_mapped_download_fault_shim cpnetflux_framed_socket_tests cpnetflux-v3-memory-bench
cmake --install build --prefix "$D/$v"
( git rev-parse HEAD
  grep -E 'CPNETFLUX_.*:BOOL|^CMAKE_BUILD_TYPE|^CMAKE_GENERATOR:' build/CMakeCache.txt
  cd "$D/$v"
  sha256sum bin/cpnetflux{,-gridftp-server,-tree-download-client} share/cpnetflux/build-info.json
) > "$D/$v.id"
ctest --test-dir build -j 6 --output-on-failure -R 'range_observability|BoundedPayloadPipeline|TransferStages|ReadyIoExecutor|ReceiveLocality|TreeHash|summary_path|MappedFileWindow|TmpfsPagePipeline|StripedDownload|SessionRecordLookup|DownloadManifest|DownloadSession|PersistentSessionTest|AutomaticDownload|automatic_download|direct_receive_smoke|mapped_download|mapped_profile|interrupted_resume|RangeCheckpointBatchTest|PersistentMappedRangeTest|PersistentRangeWriteTest|range_checkpoint_batch_smoke|v3_memory_smoke|DynamicFileQueueTest|TreeTransferOptionsTest|FramedDataSocketTest'
ssh -n r770-2 "cat $D/$v.id" | cmp "$D/$v.id" -
python3 -Bu "$E/reproduce.py" phase large:2:cp,worker,pool multi:1:cp,worker,pool
python3 -Bu "$E/reproduce.py" stock large:3:cp,worker,pool multi:3:cp,worker,pool
python3 -Bu "$E/reproduce.py" stock-repeat large:2:pool,worker,cp multi:2:pool,worker,cp
python3 -Bu "$E/reproduce.py" confirm-nodes large:2:pool,worker,cp
python3 -B "$E/analyze.py" phase stock stock-repeat confirm-nodes
python3 -B "$E/match.py" "$D/audit"
python3 -B "$E/signal.py" "$D/audit"
```

下一步在同一批下载内比较固定通道和共享池，保持线程数一致，先按分区边界交替分配，核对实际执行线程是否迁移。以完整传输时间、重传和缓冲耗尽为验收依据。继续研究单文件页分配争用，暂不按 NUMA 分布做自动切换。
