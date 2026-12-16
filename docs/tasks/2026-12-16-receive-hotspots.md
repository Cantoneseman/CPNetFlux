# CPNetFlux V3 TCP 接收端内核热点、分区写入与自动退出

**决策为保留默认直收。** 单文件接收的主要 CPU 开销集中在 tmpfs 首次分配和同文件页缓存加锁。独立分片的合并代价高。同文件内限制预备并发没有稳定优势。新的自动退出机制可以减少一个方向的性能损失，暂时只用于显式实验。还没有达到持续无损 100 Gbps。

## 关闭采样与阶段计时的安装版结果

使用全新目标文件，单位为有效 Gbps，表内为整进程中位数。R1 表示 R770-1，R2 表示 R770-2。每个方向单文件每种策略 4 次，八文件每种策略 2 次，星号处仅 1 次有效。旧自适应 prev 使用 ed258e08c，其余为 f2f32308d。每次双端同版。

|负载与方向|默认直收 cp|旧自适应 prev|可退出自适应 auto|接收线程准备 i6|
|---|---:|---:|---:|---:|
|1 × 8 GiB，R1 → R2|27.27|28.27|22.39|25.91|
|1 × 8 GiB，R2 → R1|57.74|41.01|54.73|56.56|
|8 × 1 GiB，R1 → R2|51.85|未测|45.07|未测|
|8 × 1 GiB，R2 → R1|80.60|未测|64.97*|未测|

- 新旧自适应的单文件同轮速率比变化中位为 −20.84% / +29.06%，分别胜 0/4 和 4/4。重传段中位从 1,781 / 1,471.5 降到 40.5 / 510。接收内核秒/GiB 从 2.70 / 1.67 变为 2.89 / 1.08。R2 接收时减少了重传，但付出了明显的速度代价。
- 相对同版直收，新自适应单文件同轮变化中位为 −14.7% / −7.6%，只胜 1/8。i6 为 −3.2% / −3.9%，只胜 2/8。默认直收的重传段中位只有 3.5 / 2，接收内核秒/GiB 为 2.38 / 1.03。八文件自适应三个有效配对均慢于直收。样本量小，速度和重传存在显著波动，不把局部提速当成默认增益。
- 全部 108 次传输、612 GiB、220 个目标文件均通过程序校验和独立 SHA-256。16 次函数采样、52 次阶段诊断及 40 次安装版复验分开统计。stock 的 multi-2-0-auto 在 R1 有 37 次物理丢弃和 4,646 次缺缓冲，62.98 Gbps 仅留原始行。总计纳入 107 次、604 GiB、212 个文件。39 次纳入的 stock 中 38 次有重传、25 次有缺缓冲。八文件默认反向 79.68 / 81.53 Gbps 中，前一次有 1,276 个重传段，后一次为零。

## 范围与验收

2026-12-16。R770-1 唯一开发根，R770-2 只同步固定版本。输入 ed258e08c78030851535568c9e713f7f2242b751。先在普通 tmpfs 接收路径定位 Linux 热点，再测独立文件分区的全部成本，实现单文件内分区限并发和昂贵预备自动退出。验收要求保留 V3 工作租约、CRC32C、续传与完整发布，双机相同构建，实际吞吐用全新目标和完整下载进程计时，逐文件独立 SHA-256。只有相对无开关直收获得稳定双向收益且可靠性不退化才考虑改默认值。

本轮未修改主机网络、配额、挂载、CPU 亲和性或内存策略，未建立私有大页挂载。未做 TLS、原生 verbs、磁盘持久化或长稳验证。历史 [GridFTP 对照](2026-12-15-receive-compare.md) 单独保留。本轮的 cpnetflux-gridftp-server 是 CPNetFlux 服务端程序，所有对照均跑 CPNetFlux V3。

## 第一项　接收进程在做什么

输入版不启用预备。对两个方向、单个 8 GiB 和八个 1 GiB、两种 perf 事件各取两次，共 16 次。每次只跟随下载客户端及线程，执行 CP 前降回 Su。用 perf record -F 799 -g 采样。下表合并每组两次 cycles:pp 的样本，按样本数加权。分别列出缺页及 shmem 相关调用栈、复制、网络、IRQ，以及两个指定调用者的锁慢路径。

|接收方|文件|有效样本|缺页及 shmem|复制|网络|IRQ|页缓存锁慢路径|配额锁慢路径|
|---|---|---:|---:|---:|---:|---:|---:|---:|
|R770-2|单个|36,645|84.74%|10.41%|1.80%|0.68%|31.31%|1.56%|
|R770-2|八个|22,448|75.22%|16.27%|2.64%|1.77%|0.02%|21.62%|
|R770-1|单个|14,137|75.31%|12.31%|3.54%|3.56%|12.87%|0.54%|
|R770-1|八个|10,304|64.63%|17.77%|5.47%|4.57%|0.02%|3.42%|

单文件 shmem_alloc_and_add_folio 在 R2 / R1 接收时分别出现在 59.58% / 43.77% 的精确周期样本中，其中经过 shmem_add_to_page_cache 的全体样本占比为 43.98% / 29.18%。八文件两项在 R2 分别为 51.48% / 9.44%，shmem_inode_acct_blocks 从单文件的 10.53% 上升至 34.49%。这些嵌套路径不能相加。

每次单文件约 211 万次轻微缺页，接近 8 GiB 的 209.7 万个 4 KiB 页。最慢方向的典型叶函数到调用者路径为 `native_queued_spin_lock_slowpath → _raw_spin_lock_irq → shmem_add_to_page_cache → shmem_alloc_and_add_folio → shmem_get_folio_gfp → shmem_fault`。八文件常见 `native_queued_spin_lock_slowpath → _raw_spin_lock → dquot_add_space → __dquot_alloc_space → shmem_inode_acct_blocks`。多个通道的偏移不重叠，首次分配时仍需更新同一文件的页缓存索引。分散到多个文件后，同用户配额记账仍有共享开销。

- 精确慢路径只计叶符号 native_queued_spin_lock_slowpath，按栈上最近的非锁调用者分类。包含普通加锁符号的宽口径在 R770-2 单文件为页缓存 36.43%，八文件为页缓存 0.16%、配额 24.35%。锁数据和缺页等功能分类重叠，不能相加。分类按 IRQ、缺页及 shmem、解除映射、复制、网络、其他的顺序匹配。IRQ 含进程上下文中观测到的软中断，未覆盖单独的 ksoftirqd。各百分比均以接收进程样本为分母，不能推断等待墙钟、整机瓶颈占比或直接可回收的带宽。
- 定时 cpu-clock 交叉检查的单文件缺页及 shmem 为 82.60% / 73.61%（R2 / R1 接收），但大量样本落在 _raw_spin_unlock_irq，可能受关中断导致的采样延迟影响。以精确周期事件为主，避免把开中断处解释成实际瓶颈。单文件为 16 个 512 MiB 范围，八文件为 128 个 64 MiB 范围，调度和布局同时改变。没有单独证明 NUMA、配额开关或某把锁是唯一原因。

## 第二项　独立分区能否降低总成本

在两机分别运行 [2 GiB 本地探针](../experiments/2026-12-16-receive-hotspots/part.cpp)，每台 8 种策略轮换 3 次。8 条线程各处理一个逻辑区间。计时从创建匿名文件前开始，含启动线程、映射、写入、解除映射、完整合并和关闭分片。结束后逐块读回比较各区间的确定性数据，48 次均通过。该探针的最终读回、最终文件关闭、网络、协议校验和发布不计入，不能作 CP 吞吐。

|机器|单文件八路 Gbps|分文件填充秒|单线程合并秒|含合并 Gbps|四线程合并后 Gbps|
|---|---:|---:|---:|---:|---:|
|R770-1|65.17|0.151|0.665|21.05|21.38|
|R770-2|55.28|0.199|0.856|16.29|13.81|

各列取中位数。两台当前 /dev/shm 的 FICLONERANGE 均返回 errno 95。独立分片通过 copy_file_range 写回最终文件，首次写入加速不足以支付第二次分配和复制。未将这条路径接入下载。探针正数模式的配额覆盖 memcpy，负数为独立文件的合并线程数，和下述仅限制页面准备的实现分开考察。

## 第三项　同文件分区与预备退出

提交 f2f32308df51072f42f8d2827962937e0907aebc 修改 include/cpnetflux/storage 与 src/storage 下的 mapped_file_window、tmpfs_receive_pipeline，各含头文件和实现。V3 入口与诊断位于 src/core/io/persistent_tree_transfer.cpp。覆盖 tests/unit/mapped_file_window_test.cpp 和 tools/test/run_cpnetflux_automatic_download.py。

- 普通安装下载保持直接 readv 到新文件的共享映射。仅全新自动明文 TCP 下载、符合条件的 tmpfs 区间使用实验分支。预备不认证有效字节。每通道复用至多 64 MiB 窗口，不越过租约和文件尾。
- 显式 CPNETFLUX_TMPFS_PREPARE=inline1 至 inline8 在接收线程按 1 MiB 批次 MADV_POPULATE_WRITE，按文件限制同时准备的线程。令牌只覆盖准备操作，收包、CRC、检查点及最终发布不持有令牌。最终文件原位写入，无拼接。
- adaptive 及已生效的 local_adaptive 在每文件累计至少 128 MiB 后决策。若连续两个窗口满足下列任一条件，就停止这个文件的新提交。其一，至少四分之一批次等页不少于 50 微秒，至少四分之一样本接收窗口小于 256 KiB 或积压至少 256 KiB，且预备线程 CPU 达 0.75 秒/GiB 或吞吐比前窗下滑超过 10%。其二，接收乱序增量至少 32，且预备 CPU 或等页比例超阈值。阈值为实验选择。TCP_INFO 的 tcpi_rcv_ooopack 增量受内核字段可用性、采样间隔和区间边界影响，不能代替发送端重传或网卡缺缓冲计数。
- 停止状态由同文件各范围共享。入队时再次检查，已提交批次先回收再释放映射，后续有效负载仍走 V3 直收。其他文件、固定配额及续传路径保持各自语义。无法支持页准备时退回直收，实际硬错误仍上报。自动退出只停该文件后续任务，下载级线程池按原生命周期释放。
- 带阶段计时的 trial 共 52 次。新自适应的 10 次单文件均退出一次。六次 1 GiB 均准备 316 MiB 后直收余下 708 MiB。四次 8 GiB 中三次准备 316 MiB，一次 444 MiB，分别绕过 7,876 和 7,748 MiB。四次 8 GiB 中，98.7% 至 100% 的预备批次等待至少 50 微秒，约 90% 至 93% 采到接收积压。该信号单独无法判断预备对端到端速度的贡献。逐次核对准备加绕过等于总字节，退出不重复，全部映射收回。关闭诊断的 stock 不输出这些计数，不从速度反推是否退出。

## 测试口径与复核

- 双端同版 RelWithDebInfo，版本、CMake 开关和三个程序及 build-info.json 的 SHA-256 逐行比对。两机本版 cpnetflux 的 SHA-256 为 3350330bbd50d863171e8ebf8321e0295cdb3fba53baf8c3dcee4943d2340e61。GitHub 已核对代码提交，原始版本记录在实验目录 f2f32308d.remote、两端 *.id。
- 路由和套接字端点均限定 eno17095np0 的 192.168.100.1 与 192.168.100.2，双端显式绑定。服务端两个版本用分开的监听和数据端口段以免冲突，没有按 RSS 指定端口。同一轮按方向及轮次轮换次序。版本与端口段仍相关，无法消除所有流到队列的差异。8 数据连接，256 KiB DATA 帧，V3 明文 TCP，CRC32C，verified_chunks，关闭压缩。未设置应用或每连接限速。保留原有 /dev/shm 的 usrquota、MTU 1500、收发 Ring 1024、Combined 32 / 63、cubic。首尾记录项一致只能证明采样时配置相同，不能证明出厂默认或全程独占。
- 从启动安装版 cpnetflux download 到进程返回，包含连接、准备、接收、校验、发布和退出，分母使用单调墙钟时间，分子为有效文件字节的 8 倍。服务启动、生成源数据和事后独立 SHA-256 不计入，逐轮记录独立检查耗时。无显式开关的 cp 才代表普通下载。trial 开启阶段计时。perf 包含记录器开销，不能用作吞吐。stock 关闭采样和阶段计时。三者不混算。
- 排除同一对端的额外连接、连接数量或双端端点异常、负载字节不符、换出或物理丢弃及错误的样本，保留原始行。额外复核接口计数，正向流量要求在有效字节的 100% 至 110% 内，反向不超过 2%，用于识别可能未关闭的外来流，少量交叠仍可能漏检。TCP 重传和 rx_out_of_buffer 单独列出，不能将物理丢弃为零解释成无损。窗口受限比例是发送端各数据流 rwnd_limited 总和除以 busy_time 总和。每次单独累计接收端内核秒/GiB。配对变化先逐轮求比值再取中位数，和两组中位数的比值可能不同。
- [诊断及正式吞吐汇总](../experiments/2026-12-16-receive-hotspots/results.md) 的相对项对照同轮 cp。[新旧自适应逐对明细](../experiments/2026-12-16-receive-hotspots/pairs.csv) 仅对照同轮 prev。[全部样本](../experiments/2026-12-16-receive-hotspots/samples.csv) 的 src 为发送端，1 表示 R1 → R2，2 表示 R2 → R1。one 为单个 1 GiB，large 为单个 8 GiB，multi 为 8 × 1 GiB。i4 / i6 / i8 是对应并发上限的 inline 模式。其他文件有环境与源摘要 evidence.json、采样计数 profiles.csv、每次主要加锁栈 spin.csv、分区探针数据 partition.csv。
- 原始材料保存在两端 /home/Su/experiments/CPNetFlux/2026-12-16-receive-hotspots，控制端 R1 有范围说明 scope.md、rx-* 测量 JSON、rx-*-counts 栈摘要、part1.log 和 part2.log。原始 .data 留在各自接收端。只归档精简证据、脚本和本地探针源，禁止把大文件及原始 perf 录制放进 Git。

两机先后执行构建与相关 CTest，分别 268/268 通过。覆盖并发限制、连续触发和每文件隔离、已提交工作回收、新范围绕过、非对齐尾部、自动下载、故障注入和恢复。代码提交后在 R1、R2 的同一项目路径校验安装，说明文档单独提交。构建使用两机一致的现有缓存，完整标志见 evidence.json。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-16-receive-hotspots
v=$(git rev-parse --short=9 HEAD)
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j 16 --target cpnetflux cpnetflux-server cpnetflux-client cpnetflux-file-server cpnetflux-file-client cpnetflux-file-download-client cpnetflux-tree-upload-client cpnetflux-tree-download-client cpnetflux-auth-probe cpnetflux-gridftp-server cpnetflux_unit_tests cpnetflux_mapped_download_fault_shim cpnetflux_framed_socket_tests cpnetflux-v3-memory-bench
cmake --install build --prefix "$D/$v"
ctest --test-dir build -j 6 --output-on-failure -R 'TreeHash|summary_path|MappedFileWindow|TmpfsPagePipeline|StripedDownload|SessionRecordLookup|DownloadManifest|DownloadSession|PersistentSessionTest|AutomaticDownload|automatic_download|direct_receive_smoke|mapped_download|mapped_profile|interrupted_resume|RangeCheckpointBatchTest|PersistentMappedRangeTest|PersistentRangeWriteTest|range_checkpoint_batch_smoke|v3_memory_smoke|DynamicFileQueueTest|TreeTransferOptionsTest|FramedDataSocketTest'
```

R1 项目根复核原批次。Python 3.11+，不使用 -O。重读原始 perf 要求原接收机可对本次采样运行 perf script。已有对应计数时可直接从 analyze 开始。part.cpp 使用 g++ -std=c++20 -O3 -pthread 编译，本地探针需在两机分别运行，输出保存在各自独立路径。

```bash
E=docs/experiments/2026-12-16-receive-hotspots
python3 -B "$E/collect.py" perf perfcycles
python3 -B "$E/analyze.py" perf perfcycles trial stock
python3 -B "$E/extract.py"
```

如需另开一批，须先核实两个固定版本在双端的安装目录与 .id 记录，确认空间和直连空闲，使用新名字。这里的计数和分析针对新批次，分析程序将重新生成实验目录下的 audit 文件。复验后可按上面的原批次命令重建。

```bash
CPNETFLUX_RX_VERSION=ed258e08c python3 -Bu "$E/reproduce.py" perf-02 large:2:cp multi:2:cp
CPNETFLUX_RX_VERSION=ed258e08c python3 -Bu "$E/reproduce.py" perfcycles-02 large:2:cp multi:2:cp
python3 -B "$E/collect.py" perf-02 perfcycles-02
CPNETFLUX_RX_VERSION=f2f32308d python3 -Bu "$E/reproduce.py" trial-02 one:3:cp,i4,i6,i8,auto,prev large:2:cp,auto,prev,i6
CPNETFLUX_RX_VERSION=f2f32308d python3 -Bu "$E/reproduce.py" stock-02 large:4:cp,auto,prev,i6 multi:2:cp,auto
python3 -B "$E/analyze.py" perf-02 perfcycles-02 trial-02 stock-02
```

## 下一步

优先对 R2 单文件在相同租约、相同连接数下改变首次接触相邻页的时间分布。以直收作为每个文件的起点，试验有界的页准备，按相同字节窗口比较有效吞吐、等待与 CPU 成本。验证错开各通道同一时刻的准备能否同时减少 shmem_add_to_page_cache 的锁慢路径和总 CPU。不得只用积压决定加并发，不按主机名选择。保留无准备对照，检查关闭诊断时的两向重复收益、重传和发布。若每页分配和配额成本仍占主导，优先研究直接向最终文件批量提交的不同方式，继续把额外复制和整理纳入墙钟。
