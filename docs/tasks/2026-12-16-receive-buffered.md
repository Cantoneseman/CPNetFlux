# CPNetFlux V3 TCP 接收缓冲与文件首次写入

2026-12-16。R770-1 为唯一开发根，R770-2 同步验收。输入 8c81c91db5cd905d24fef95d2836f29a4e285641，实测 [7704526a3bf9accdeaabf6d766f5f67da5d061fc](https://github.com/Cantoneseman/CPNetFlux/commit/7704526a3bf9accdeaabf6d766f5f67da5d061fc)。两机固定同一提交和安装包。R1 和 R2 分别表示 R770-1 和 R770-2。

## 决策

**保留默认直收。** 8 GiB 单文件由 R2 接收时，独立写线程配合有界队列在四组完整配对中全部胜出，速率比变化中位 +55.2%。反向三组只胜一次，变化中位 −6.5%。1 GiB 两向都回退。接收端仍有明显的同文件页缓存锁竞争，实验路径有额外的内存与错误处理成本。现阶段无法保证自动选择策略后能在新机器上获益，也未达到双向 100 Gbps。

安装版整次下载有效 Gbps 中位，关闭阶段计时和 perf。每组以同一批次、同一轮、同一方向、同一负载的三种策略全部通过为准，轮换执行顺序。未筛选最快单次。

|负载|方向|完整组|默认直收 cp|同线程复制 copy|独立写线程 q8|
|---|---|---:|---:|---:|---:|
|1 × 8 GiB|R1 → R2|4|22.38|24.89|34.67|
|1 × 8 GiB|R2 → R1|3|54.61|56.17|50.87|
|8 × 1 GiB|R1 → R2|2|48.19|54.39|51.68|
|8 × 1 GiB|R2 → R1|2|77.97|75.84|76.03|

- R2 收单文件时，q8 为 32.10–37.35，cp 为 21.56–23.72 Gbps。单看专门补跑的 stock-nodes 三组，q8 和 cp 中位为 32.83 与 23.00 Gbps，配对变化中位 +42.8%。完整四组中，内核秒/GiB 从 2.85 降到 2.31，用户秒/GiB 从 0.03 升到 0.23。重传段中位从 10 升到 206.5，接收缺缓冲次数从 0 升到 137.5。使用队列的最差一次出现 2,391 次缺缓冲。
- R1 收单文件时，q8 的内核秒/GiB 从 1.04 升到 1.48，重传段中位从 84 升到 585。copy 单文件同轮速率变化中位分别为 +10.6% / +4.8%，在 R1 收八文件时为 −2.7%。重复数有限。历史不同时间的默认速度有波动，不能外推保底收益。
- 首批 stock 里两次 R1 发单文件直收 37.44 和 34.66 Gbps、一次 q8 为 25.03 Gbps，均捕获额外连接。按同一规则排除并保留原始行。剔除的两次直收很快，可能放大收益。stock-nodes 独立补跑三轮。普通计时 39 次，36 次有效，三项齐全共 33 次，另三次有效但缺配对的结果保留在[分批统计](../experiments/2026-12-16-receive-buffered/results.md)。[完整配对表](../experiments/2026-12-16-receive-buffered/matched.md)给出每组次数、范围和 CPU 指标。

## 代码与边界

本轮要验证收包与写入文件首次分配页面能否重叠，保留 V3 租约、CRC32C、文件事务、检查点和最终发布。未更改线程亲和性、网络、挂载、系统内存策略或传输速率。没有测试磁盘持久化、TLS、原生 verbs、GridFTP 或长稳表现。项目依据仍为 [研究基线](../RESEARCH_BASELINE.md)。

- `src/apps/download_cli.cpp` 与 `include/cpnetflux/config/{tmpfs_receive_mode,tree_transfer_options}.h` 提供仅用于实验的显式请求。默认关闭。新下载的普通自动 TCP 只有在已打开的事务描述符实际属于 tmpfs、支持独立范围写、启用 CRC32C 且单文件 64 MiB 至 8 GiB 时进入试验。恢复请求跳过。拒绝同时配置冲突的页准备、批写及写池等选项。
- `src/core/io/persistent_tree_transfer.cpp` 与同名头文件复用已有有界管线。cp 通过 readv 写入文件映射。copy 先收帧并校验，在同一线程向租约内的窗口复制。q2、q8、q16 在相同复制后端上用每个活动范围一个写线程，按序消费并回收缓冲，队列深度分别为 2、8、16 帧。cap 在 q8 上另加六个写许可。p8 以深度 8 走 pwrite 对照。写完才能推进认证进度，完成文件前排空并等待写线程退出。普通直收的缓冲回退仍走原有写入。
- `CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE` 的取值分别为 off、inline、queue、pwrite。诊断由 `CPNETFLUX_PAYLOAD_PIPELINE_DEPTH` 选择深度。8 通道 q8 每通道最多排 2,097,184 字节，含帧前缀。阶段所有者上界 29,360,576 字节，含额外的在途和回收槽位。q16 上界 46,138,048 字节。64 MiB 预算只约束阶段数据，不含传输池、文件映射、线程栈、元数据和 tmpfs 文件页。
- `src/core/io/tree_transfer_client.cpp` 汇总请求模式与实际缓冲写入字节。开阶段计时时另记真实后端、写入完成时执行线程的 NUMA 节点、排队和等待。普通计时要求实验模式写入量等于整份负载，防止未生效的环境变量混入。
- `tools/test/run_cpnetflux_automatic_download.py` 新增非法选项、非整帧尾部、混合大小、队列上界、许可、mmap ENOMEM 未发布、恢复走原路径和文件 SHA-256 验证。映射建立成功后若空间或配额耗尽，用户态存储仍可能触发 SIGBUS 终止下载进程。沿用显式映射试验关闭 core dump 的处理。故障注入覆盖 mmap 返回错误，没有证明能从 SIGBUS 在线恢复。

## 诊断

1. 双向 1 GiB 单文件各模式两轮。直收 21.16 / 43.90，copy 21.99 / 45.82，q8 19.00 / 35.59，p8 13.79 / 21.48 Gbps。q8 的 64 个范围全部触及队列上限。R2 / R1 作为接收端时，生产者等候中位为 2.497 / 0.920 线程秒，消费者 0.010 / 0.009 线程秒。各通道累加时间存在重叠。队列更深只能缓解部分等待，限制为六个写许可又引入 0.747 / 0.352 线程秒的竞争。
2. R2 接收 8 GiB 的 phase-nodes 只启用阶段计时。直收两次 22.99、26.14，q8 两次 34.65、30.64 Gbps。每轮 16 个范围都填满过队列。写线程等数据 0.025、0.010 线程秒，收包线程等槽位 7.435、10.191 线程秒。q8 在节点 1 上完成 95.82%、88.13% 的字节，直收分别为 62.28%、76.77%。该观测只描述每帧完成时的 CPU 所在节点，文件页的物理位置及调度因果关系仍未确认。
3. 在 R2 对接收进程做 cycles:pp 799 Hz 调用栈采样。有效 cp 三次、copy 一次、q8 两次。页缓存锁慢路径按叶函数 native_queued_spin_lock_slowpath 的最近非锁调用者 shmem_add_to_page_cache 计。cp 占 33.01%，q8 仍占 31.19%。缺页及 shmem 占比 86.01% 与 74.97%，复制相关 9.28% 与 14.05%。IRQ、缺页、解除映射、复制、网络按顺序分类，符号缺失会进入其余类别。锁与功能分类重叠。采样时 q8 的两轮执行节点少数侧比例为 37.50% 与 45.19%，较只开阶段计时明显分散。进程外层还包含 perf 开销，不以采样速度做性能比较，不能据此量化普通测试中的锁节省。
4. R1 [本机分项](../experiments/2026-12-16-receive-buffered/first.csv)以 8 线程共写 1 GiB，单文件与八文件轮换五轮。首次写、保留映射覆盖、撤销后重映射覆盖的单文件中位为 133.2、8.7、45.1 ms。八文件为 73.4、8.7、45.1 ms。首次和重映射的单文件轻微缺页中位同为 262,145。重映射后单文件与八文件差距接近消失，支持优先研究共享文件首次分配。局部计时从就绪屏障释放至线程退出，使用重复块，逐次替换数据并全量读回。未含文件创建、映射和验证。另做 [R1 回环](../experiments/2026-12-16-receive-buffered/loopback.csv) 21 次，1 GiB 的 cp、copy、q8、p8 分别为 48.54、45.42、42.09、21.96 Gbps。两类本机实验均单独保存。

## 复验和证据

双机共 81 次、452 GiB、165 个目标文件均经独立 SHA-256 核验。排除 3 次普通计时、4 次采样，均因共享连接和流数不符。有效 74 次、396 GiB、158 个文件。包含 36 次普通计时、32 次阶段诊断和 6 次进程采样。每轮以源文件逻辑字节乘 8 除以客户端进程启动至退出的墙钟秒数计算十进制 Gbps。含连接、分配、复制、CRC32C、排队、检查点和最终发布。独立 SHA-256 与生成测试源位于计时外。源和目标均使用普通 /dev/shm，目标每轮新建。关闭压缩，自动 8 通道、256 KiB 逻辑帧，无人为速率限制。

双机控制与数据显式使用 192.168.100.1 / 192.168.100.2，路由 eno17095np0。两端 MTU 1500。CPNetFlux 经 RDMA 网卡运行 V3 明文 TCP。对照服务是 CPNetFlux 自身的 `cpnetflux-gridftp-server`。没有启动外部 GridFTP。每批前后对比路由、网卡、队列、卸载、Ring、RSS 表、qdisc、所列内核参数及挂载信息。记录项一致，仅表明前后值相同，无法证明历史从未调优。检查 TCP 套接字事件、四元组、确认字节、接口字节、物理丢弃和换出。未按重传或接收缓冲耗尽次数剔除样本。

原始证据放在两机 `/home/Su/experiments/CPNetFlux/2026-12-16-receive-buffered`，汇总与脚本在[实验目录](../experiments/2026-12-16-receive-buffered/)。包含 samples.csv、profiles.csv、evidence.json 与可离线重算的 match.py。实验开始前已记录 scope.md。R1 推送后远端回读 7704526a3bf9accdeaabf6d766f5f67da5d061fc。两端构建为 RelWithDebInfo，安装的 cpnetflux SHA-256 为 `fce346b51cc746b53b3df69a68f84b39ecf3a62486888754b7f6d4bebec94c86`。两端相关 CTest 各 316 项全通过。重算所有汇总并逐字节比对。旧实验文件和现有未跟踪文档保持原状。

下列命令记录验收方式。重跑时将两端固定到相同代码版本，使用新实验目录。两端分别配置、构建、安装和测试，互传前比对完整 .id 及安装版本。R1 单独执行后续实验，脚本拒绝覆盖既有批次。已有证据可直接执行最后的分析与配对命令。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-16-receive-buffered
E=docs/experiments/2026-12-16-receive-buffered
v=7704526a3
export CPNETFLUX_RX_ARTIFACTS="$D" CPNETFLUX_RX_VERSION="$v"
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j 16 --target cpnetflux cpnetflux-server cpnetflux-client cpnetflux-file-server cpnetflux-file-client cpnetflux-file-download-client cpnetflux-tree-upload-client cpnetflux-tree-download-client cpnetflux-auth-probe cpnetflux-gridftp-server cpnetflux_unit_tests cpnetflux_mapped_download_fault_shim cpnetflux_framed_socket_tests cpnetflux-v3-memory-bench
cmake --install build --prefix "$D/$v"
{ git rev-parse HEAD
  grep -E 'CPNETFLUX_.*:BOOL|^CMAKE_BUILD_TYPE|^CMAKE_GENERATOR:' build/CMakeCache.txt
  cd "$D/$v"
  sha256sum bin/cpnetflux{,-gridftp-server,-tree-download-client} share/cpnetflux/build-info.json
} > "$D/$v.id"
cd /home/Su/projects/CPNetFlux
ctest --test-dir build -j 6 --output-on-failure -R 'BoundedPayloadPipeline|TransferStages|ReadyIoExecutor|ReceiveLocality|TreeHash|summary_path|MappedFileWindow|TmpfsPagePipeline|StripedDownload|SessionRecordLookup|DownloadManifest|DownloadSession|PersistentSessionTest|AutomaticDownload|automatic_download|direct_receive_smoke|mapped_download|mapped_profile|interrupted_resume|RangeCheckpointBatchTest|PersistentMappedRangeTest|PersistentRangeWriteTest|range_checkpoint_batch_smoke|v3_memory_smoke|DynamicFileQueueTest|TreeTransferOptionsTest|FramedDataSocketTest'
ssh -n r770-2 "cat $D/$v.id" | cmp "$D/$v.id" -
python3 -B "$E/loopback.py"
g++ -Wall -Wextra -Werror -std=c++20 -O3 -pthread "$E/first.cpp" -o "$D/first"
"$D/first" > "$D/first.csv"
python3 -Bu "$E/reproduce.py" trial one:2:cp,copy,q2,q8,q16,p8,cap
python3 -Bu "$E/reproduce.py" stock large:3:cp,copy,q8 multi:2:cp,copy,q8
python3 -Bu "$E/reproduce.py" stock-nodes large:3:cp,copy,q8
python3 -Bu "$E/reproduce.py" perfcycles-nodes large:2:cp,copy,q8
python3 -Bu "$E/reproduce.py" perfcycles2-nodes large:2:q8,cp
python3 -Bu "$E/reproduce.py" phase-nodes large:2:cp,q8
python3 -B "$E/collect.py" perfcycles-nodes perfcycles2-nodes
python3 -B "$E/analyze.py" trial stock stock-nodes perfcycles-nodes perfcycles2-nodes phase-nodes
python3 -B "$E/match.py" "$D/audit"
```

## 下一步

先做同线程数的控制实验。让一个独立线程直接向文件映射 readv，和队列模式保持相同的写线程生命周期、范围大小与启动顺序，比较是否无需额外复制也能获得节点集中效果。用阶段内固定窗口观察写入节点、认证进度、积压和重传，避免测量本身改变调度。只在确认速率、错误传播、内存和双向回退风险后考虑按文件自动选路。优先解决映射存储失败时进程异常退出风险。
