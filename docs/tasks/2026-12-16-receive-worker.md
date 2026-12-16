# CPNetFlux V3 独立线程直收与执行节点

2026-12-16。输入 4c0dcb687c3aa34548784c22bd600f17bb1f7f64，实测 [eeec19609aaf7032fe841b8c6308e6577f16dacd](https://github.com/Cantoneseman/CPNetFlux/commit/eeec19609aaf7032fe841b8c6308e6577f16dacd)。R770-1 单人开发，R770-2 同步构建。执行前记录范围、非目标、文件和验收要求，见两机实验目录中的 R1 scope.md。沿用[研究边界](../RESEARCH_BASELINE.md)。

## 决策与普通安装版结果

**保留默认直收。** 本轮让独立线程独占连接，直接接收一个范围的数据，检验[上轮队列实验](2026-12-16-receive-buffered.md)的收益能否在没有额外用户态载荷复制时保留。单文件慢方向有收益，但第二批出现反转，反向多文件四次都退步。还没有达到稳定 100 Gbps。

下表是关闭阶段计时、独立采样和压缩时的进程有效 Gbps 中位。速度比先按同批同轮计算，再取中位。R1 和 R2 分别表示 R770-1 和 R770-2。

|方向|负载|原直收 cp|独立线程直收 worker|配对变化|worker 胜|
|---|---|---:|---:|---:|---:|
|R1 → R2|1 × 8 GiB|23.72|30.61|+31.2%|5/7|
|R2 → R1|1 × 8 GiB|56.75|55.76|−1.1%|2/7|
|R1 → R2|8 × 1 GiB|40.66|46.38|+12.9%|3/4|
|R2 → R1|8 × 1 GiB|79.19|70.48|−10.8%|0/4|
|R1 → R2|1 × 1 GiB|28.68|34.53|+30.3%|1/2|
|R2 → R1|1 × 1 GiB|44.33|42.94|−3.1%|0/2|

- stock 首批 R2 收单个 8 GiB，cp、worker、深度 8 的队列 q8 分别为 22.87、31.11、32.02 Gbps，四组 worker 全胜 cp。每 GiB 内核 CPU 秒分别为 2.77、2.01、2.50，用户 CPU 秒约 0.036、0.034、0.233。每次进程主动上下文切换中位为 3,135、3,211、33,320.5，重传段为 1.5、5.5、84。独立线程能在这四组里接近队列吞吐，额外复制和生产者等待都可省去。
- stock-repeat 交替顺序重测，两条直收路径 R2 收单个 8 GiB 分别为 28.26、27.56 Gbps。worker 仅胜一轮，同轮变化中位 −8.7%。这些未开诊断的记录没有执行位置数据，不能把反转直接归因给 NUMA。首批与复测均保留。
- 八文件在 R2 接收时 worker 的接收缺缓冲次数中位从 0 升到 581.5，R1 接收时从 320 升到 845。八文件每轮合计有更多范围，逐范围创建线程的代价需要单独控制。[完整配对表](../experiments/2026-12-16-receive-worker/matched.md)含 CPU、切换、重传和缺缓冲。q8 只参与首批普通计时，跨列比较以同一批次为准。

## 实现与验证

- 在 `src/apps/download_cli.cpp`、`include/cpnetflux/config/tmpfs_receive_mode.h` 增加显式选项 `CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE=worker`。限新建的合格自动 TCP 下载、实际 tmpfs 描述符、CRC32C、64 MiB 至 8 GiB 的范围文件。恢复沿用原路径。未开启时保持原策略。
- `src/core/io/persistent_tree_transfer.cpp` 将已有 V3 载荷循环封装为同步调用单元。每个活动范围启动一个独立线程，原通道线程等其返回，连接和当前工作租约只有一个执行者。仍由内核 readv 将载荷写入映射，保留校验、认证、边界回退和错误传递，主线程在工作线程返回后处理检查点与结果。没有把 q8 的用户态映射 memcpy 引入新路径。两种架构线程数相近，q8 有两个线程并行工作，worker 的原通道线程等待，无法将所有差异单独归因于复制。
- 同名头文件与 `src/core/io/tree_transfer_client.cpp` 报告实际 worker 直收字节及线程诊断。使用 `--phase-timing on` 和 `CPNETFLUX_TMPFS_WINDOWS=1` 记录每个范围内连续 64 MiB 的完成进度、分节点字节和相对范围开始时间。单个范围最多 128 段。每个完整窗口计至最后一帧写完，尾部不足窗口在返回原线程时采时。每帧完成时采集执行 CPU 所在节点，文件页物理位置未测量。普通计时只检查实际路径字节，实验累计 310 GiB 通过 worker 直收。
- `tools/test/run_cpnetflux_automatic_download.py` 验证独立线程 ID、非整帧尾部、字节覆盖、关闭映射、错误传播、恢复和 SHA-256。首次 CTest 317/318。原截断测试只接受 TCP scatter receive failed，实际在新映射的 fstat 提前发现 backing file truncated。更新 `tools/test/mapped_download_fault_shim.cpp` 和 `tools/test/run_mapped_download_fault_smoke.py`，要求成功截断的标记并检查两种明确的错误之一。保留未发布、部分进度、对端退出和恢复哈希断言。修正后两端各 318/318，R1 又连续四次通过截断测试。

## 执行节点与进度

两机的网络接口位于节点 0。R1 在线节点只有 0，R2 有 0、1。合计 36 次诊断、3,936 个窗口。下述观察限定为 R2 接收 8 GiB 单文件的 24 次诊断，包含默认直收、队列及独立线程变体，不能与普通测速合并。

- 将两个节点中完成字节较少一侧的占比作为分散程度，取值 0% 至 50%。它与吞吐的 Pearson 相关系数为 −0.931。worker 单独八次为 −0.927。跨策略合并可能混入调度和批次影响。只凭这组观测不能判定因果。
- 同一 worker 在两节点各完成一半字节时为 21.84 Gbps，约 95% 集中在一个节点时为 41.06 Gbps。cp 的一次观测中，按文件偏移分开的前后各八个范围，少数侧占比从 7.6% 变为 34.6%。各范围并行执行，前后表示文件位置。用不同范围的相对时钟无法拼出全机同一时刻的并发分布。
- group-nodes 复用 24 个候选通道线程，first 取前八个，group 优先同一执行节点，二者随后均使用 worker 接收。全部六次中初始八个通道线程都在节点 0。group 三轮分别为 39.66、25.23、36.06 Gbps，普通 worker 为 22.47、32.68、42.30。group 仅赢一次。这个对照没有形成稳定的初始节点差异，不能说明分组有效。候选通道线程的位置也无法约束随后产生的接收线程。

## 证据与复验

共 104 次双机传输，706 GiB、244 个文件，全部通过独立 SHA-256 和链路审计，无排除。普通计时 68 次，460 GiB。其余 36 次启用阶段计时，单独分析。每次使用全新的普通 /dev/shm 目标和 8 通道，256 KiB 逻辑帧。整进程逻辑比特数除以进程墙钟秒数，计入连接、线程启动和回收、文件准备、CRC32C 和结果发布。测试源生成与独立 SHA-256 在计时外。未测试 TLS、磁盘、原生 verbs、外部 GridFTP 或长稳。q8 沿用显式实验路径的 SIGBUS 风险，见上轮报告。

显式使用 192.168.100.1 与 192.168.100.2、eno17095np0，V3 明文 TCP。MTU 均为 1500。未更改网卡、网络、挂载、线程亲和性和速率限制。每批比较接口与路由、队列、Ring、卸载、RSS 表、中断合并、指定内核参数、挂载等项的起止快照。相同仅说明记录项首尾一致，不能证明出厂默认。按每轮连接、接口流量、TCP 计数、物理错误和换出审计，重传与接收缺缓冲均保留。

[分批结果](../experiments/2026-12-16-receive-worker/results.md)、[逐轮数据](../experiments/2026-12-16-receive-worker/samples.csv)、[窗口数据](../experiments/2026-12-16-receive-worker/windows.csv)、[环境和版本](../experiments/2026-12-16-receive-worker/evidence.json)。两端原始记录在 `/home/Su/experiments/CPNetFlux/2026-12-16-receive-worker`，仅汇总与脚本进入仓库。GitHub 推送回读 eeec19609aaf7032fe841b8c6308e6577f16dacd。两端 RelWithDebInfo 安装的 cpnetflux SHA-256 为 `878b3cfcf8e435372c64fd002df748d927be1e60718e7b58764ab07c8e8e2031`。安装版本、配置、三个程序与构建信息哈希在互传前核对。两端同一代码提交构建，实验脚本从 R1 运行并通过管理 SSH 调用 R2。

复核现有数据可运行最后两条 Python 命令。重测需要为两机准备新目录，使用固定代码版本，先在两端分别构建、安装、测试及生成 .id，复验脚本使用本轮文档提交提供的副本。既有批次拒绝覆盖。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-16-receive-worker
E=docs/experiments/2026-12-16-receive-worker
v=eeec19609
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
ctest --test-dir build -R '^cpnetflux_mapped_download_fault_smoke$' --repeat until-fail:4 --output-on-failure
ssh -n r770-2 "cat $D/$v.id" | cmp "$D/$v.id" -
python3 -Bu "$E/reproduce.py" phase one:1:cp,worker,q8 large:2:cp,worker,q8
python3 -Bu "$E/reproduce.py" stock large:4:cp,worker,q8 multi:2:cp,worker,q8 one:2:cp,worker,q8
python3 -Bu "$E/reproduce.py" stock-repeat large:3:worker,cp multi:2:worker,cp
python3 -Bu "$E/reproduce.py" trace-nodes large:3:worker,cp,q8
python3 -Bu "$E/reproduce.py" group-nodes large:3:worker,first,group
python3 -B "$E/analyze.py" phase stock stock-repeat trace-nodes group-nodes
python3 -B "$E/match.py" "$D/audit"
```

## 后续交接

优先把每范围新建线程与可复用工作线程对照。限制工作线程总数，仍由一个线程独占当前连接和租约。按共享单调时钟对齐各通道窗口，检查实际执行节点迁移、认证进度和重传。双向都做单文件与八文件复测。首段节点提示不足以作为全程决策，暂不自动选路。
