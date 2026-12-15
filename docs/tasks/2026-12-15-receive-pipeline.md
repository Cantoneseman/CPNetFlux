# CPNetFlux V3 TCP 接收页流水线与首次写入并发

本阶段在 R770-1 开发，仅将固定提交同步到 R770-2。输入 aeff166aba78b595e849630ce73bcca048d27c70。目标是提高真实下载到普通 tmpfs 的吞吐，减少同文件的首次写入争用。普通默认路径只有在双向有可重复收益、无可靠性退化时才更换。非目标包括改变主机网络、绑核、额外挂载、手动限速、改变 CRC、改变断点和发布语义。此轮未测磁盘持久化、TLS、原生 verbs 或 GridFTP。上一阶段的 [GridFTP 对照](2026-12-15-receive-compare.md) 单独保留。

## 关闭阶段计时的安装版复验

保留原直收默认值。新设计有局部收益，重复测试没有得到稳定的双向提升。还没有达到 100 Gbps 或持续无损。以下为 stock 批次整进程中位数，单位 Gbps，括号为纳入的轮数。前后版本两侧各自同版，旧安装包与本轮包分开运行。旧版和新版默认设置都没有设置实验开关。

|文件与方向|输入版 aeff166ab|本版 115cde963 默认|同版 adaptive|同轮 adaptive 胜场|
|---|---:|---:|---:|---:|
|1 × 8 GiB，R1 → R2|24.22 (3)|28.60 (3)|26.25 (3)|0/3|
|1 × 8 GiB，R2 → R1|56.67 (3)|56.25 (3)|38.36 (2)|0/2|
|8 × 1 GiB，R1 → R2|未测|51.26 (2)|两次有物理丢弃|无有效对|
|8 × 1 GiB，R2 → R1|未测|80.93 (2)|54.85 (2)|0/2|

- 单文件本版默认与 adaptive 的配对速率变化中位为 −18.3% / −33.1%。R2 接收的内核秒/GiB 中位从 2.20 增至 2.82，重传段从 7 增至 2,031。R1 接收的对应组中位从 1.04 增至 1.78，重传段从 3 增至 2,871.5。R1 的预备组少一轮，原始三轮中有一次 21 个接收物理丢弃。当网络窗口受限降低时，CPU 成本和缺缓冲也在上升。只根据窗口或等待提高并发会误判。现有控制器无法观察全链路的重传成本。
- 不把默认 24.22 到 28.60 计成预备功能收益。两版默认都没有提前准备页，旧版正向单次结果范围 22.21–34.56，新版 27.91–36.02，样本少、两组范围重叠。新版本还增加了统计结构和判断。未证明默认路径稳定提速。
- 4 个批次共 119 次传输，588 GiB，273 个目标文件实例，独立逐文件 SHA-256 全部匹配。通过测量审计 110 次，516 GiB，229 个文件实例。1 次明确有其他端口的连接，8 次接收物理丢弃。8 次都出现在开启准备的组，属于需正视的不利结果。计入的 110 次中 97 次有数据重传，60 次 rx_out_of_buffer 增长。stock 的 10 次本版默认有 9 次重传，2 次缺缓冲。前后快照相同不等于通道持续无损。
- 后续优先比较同一文件与多个文件的内核首次分配及锁等待。先用只读采样区分缺页、共享文件元数据争用、跨节点执行和软中断的实际成本，再考虑分配批次与直收调度。控制器应同时评价接收 CPU 成本、重传或缓冲压力，能自动退出慢路径。继续以普通安装整进程、独立 SHA-256、网络计数和双向重复配对作为验收依据。

## 为什么保留默认直收

- 第一批 6e86d34b3 的 1 GiB 单文件中，R2 接收固定 6 路准备为 33.58 Gbps，直收 18.56，三次配对都更快。R1 接收为 38.14 对 43.79，三次都更慢。固定并发效果与方向有关。8 GiB 单文件 R2 接收时直收 24.44，固定 4 路 27.78，自适应 32.57。后者三次中两次快，重传段中位从 2 升至 2,130。反向和八文件的自适应组各有两次或一次被排除，仅剩一组有效配对，不据此宣称稳定差值。
- 页位置的相关性值得检查。R2 接收 8 GiB 的三次 adaptive 中，采样首页落在同一节点的比例为 100%、65.4%、93.1%，吞吐依次 36.84、22.58、32.57 Gbps。等页时间合计 5.12、16.72、7.52 线程秒。预备完成仍赶不上接收，约九成批次在检查时还没完成。不能把等待时长直接加到墙钟时间。
- 115cde963 的同版独立拆分在 R2 进行。8 GiB 单文件三次 local_adaptive 的 6,144 个批次首页都在首选节点，吞吐 27.55、24.86、35.36 Gbps。普通直收为 21.54、35.95、30.90。两组中位分别为 27.55 与 30.90，同轮速度比中位为 +14.4%，三对样本排序不同会改变中位数结论。只用 local 为 22.38。1 GiB 组合模式同轮变化中位仅 +0.3%，四次两胜。八文件的组合两次都有物理丢弃，均排除。集中分配本身不足以稳定恢复吞吐，CPU 执行位置、分配争用与网络回压仍有混杂。
- 使用 C++ 单机临时文件探针对比普通首次写、MADV_POPULATE_WRITE 和 fallocate，探针源与输出见 R1 实验目录 probe.cpp、probe1.log、probe2.log、placement.cpp、placement.log。R2 1 GiB 直接首次写含解映射为 28.01 / 53.67 Gbps，4 路准备再写为 37.22 / 37.49。探针耗时包括创建工作线程和解映射，未包含真实网络与应用 CRC。没有用纯内存速度替代文件传输结果。

## 实现与限制

1. 6e86d34b3d47b75da5ffaadc66ae85645850b8b1。在已有 V3 明文 TCP 自动下载、普通 tmpfs、全新分范围文件、CRC32C 和 1 MiB 对齐块上，使用现有 64 MiB 共享映射。异步 MADV_POPULATE_WRITE 准备下一批最多 4 MiB，当前批次在原路径 readv。一个活动映射最多一件未完成任务。切换窗口、失败或放弃租约均先等待再解映射。准备不存入数据，不登记进度，依然在收到内容和完成校验后登记。未支持的内核退回原直收，内存不足报告失败。恢复跳过页准备。
2. 每次下载共享最多 8 个准备线程，文件独立控制活跃任务数。CPNETFLUX_TMPFS_PREPARE 为实验开关。未设置或 off 走原直收，1 至 8 指定固定上限。adaptive 从 4 开始，依据前一批已校验接收量累计约 128 MiB 的速率，以 50 微秒等页和 256 KiB 的接收窗口低值或待收积压为信号。等页与压力各覆盖至少四分之一采样时尝试增加并发，两项均低时尝试减少。收益小于 3% 时退回，冷却三个区间。观察的是有效接收进展与 TCP 压力，未直接读取 NIC 缓冲耗尽计数用于控制。rx_out_of_buffer 为独立核验。计数按批次取样，区间末尾最后一批可能不计入控制，最终有效字节以校验后下载结果为准。
3. 115cde96392486f6aee1ca554d927858d00aec37。local 在具备多个允许内存节点时，让同一下载的直接接收线程优先使用首个符合条件的线程当时所在的 NUMA 节点。local_adaptive 让页准备线程采用该偏好并执行自适应。两者在此处只涉及线程级 MPOL_PREFERRED，允许内核回退，保留已有自定义策略，离开作用域恢复。单节点不启动这两种实验模式的页准备线程。未改变 CPU 亲和或系统 NUMA 策略。preferred_node 说明设置成功，不能证明每页实际位置。只有准备模式按每批首页查询了物理节点。无权限、不能选择节点或内存回退时不可据此承诺位置。

## 计时与判读

从接收端已安装 cpnetflux download 子进程启动到退出，包含进程创建、协商、映射、页准备、校验、文件发布与 JSON 摘要。数据生成、常驻服务启动、独立 SHA-256 审计在计时外。所有任务使用新目标，未跳过恢复字节，未压缩，自动 8 条数据连接，256 KiB 数据帧，经 192.168.100.1 与 192.168.100.2 的 eno17095np0 直连，显式绑定。源数据由确定性 AES-CTR 字节流产生。统计量为文件有效字节乘八除整进程秒数，单位十进制 Gbps。协议开销另存于原始 JSON。

同批每个方向、负载、轮次轮换策略顺序。成对变化取同轮速度比减一的中位数，与两列中位数直接相除可能不同。排除观测到其他连接、数据连接或字节证据不全、物理错误或丢弃和换出。重传、接收端缺缓冲和低速作为实验结果保留。窗口受限百分比为发送端八条数据连接累计 rwnd_limited_us 除累计 busy_time_us。等待时间和准备 CPU 时间按通道求和，可重叠。窗口受限降低也可能同时出现重传和总吞吐下降。内核秒/GiB 只取下载子进程的 ru_stime，主机总 CPU 另列。

两端本轮采样 MTU 1500、RX/TX Ring 1024、CUBIC、已有 /dev/shm。每批前后比对路由、链路、驱动、队列、Ring、offload、合并、RSS 表、qdisc、TCP 缓冲和挂载。仅证明采集项一致，无法证明没有历史调整。R1 允许内存节点 0，R2 允许 0 和 1。两端 Combined 通道数分别为 32 和 63。未手选源端口或 RSS 队列。测试服务固定监听端口窗口，使用应用自动连接和内核调度。

## 复核与交接

- [逐次记录](../experiments/2026-12-15-receive-pipeline/samples.csv) 包括全部样本和排除标记。[分组统计](../experiments/2026-12-15-receive-pipeline/results.md) 只用通过观测审计的样本，胜场只统计同批同轮两臂均通过的配对。[版本与摘要](../experiments/2026-12-15-receive-pipeline/evidence.json) 保留双端一致的完整版本、构建配置、程序 SHA-256、数据源 SHA-256 和配置快照 SHA-256。
- one 为 1 × 1 GiB，large 为 1 × 8 GiB，multi 为 8 × 1 GiB。src 1 表示 R1 到 R2。old 为本阶段输入安装版，cp 为对应提交的未设开关版本。f2/f4/f6/f8 为固定配额，auto 为 adaptive，ahead 为 local_adaptive，local 为直接接收内存偏好。stock 前缀批次关闭阶段计时，只有 cp、old 是普通下载，其他批次均开启阶段计时。
- sweep 批次等待其他传输时，下一次准备阶段收集旧事件出现 NETLINK_SOCK_DIAG ENOBUFS。未开始该次下载，保留前 45 次。finish 在独立批次完成余下 17 次。之后每次在空闲检查后新建观测，在结束取数后关闭，不调整网卡、TCP 或系统设置。
- 两端均构建并安装指定目标，配置与程序指纹完全一致后互传。6e86d34b3 两端各 264 项，115cde963 两端各 265 项相关 CTest 通过。涵盖窗口转换、等待和回收、越界、并发反馈、内存策略、故障模拟、恢复、持久会话及帧校验。注入 mmap 和页准备 ENOMEM 时大文件不发布，恢复可通过逐文件 SHA-256。完整测试输出在两机实验目录各自版本的 .ctest。未运行全项目所有测试。
- 数据及原始命令在 R1 的 /home/Su/experiments/CPNetFlux/2026-12-15-receive-pipeline。相同路径的 R2 留有构建和接收端证据。运行脚本的 tag 必须新建，不能复用已有目录。旧版 aeff166ab 的安装目录和 .id 引自前一轮 receive-compare。只复核历史证据时无需重新传输。在项目根目录运行以下命令。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-15-receive-pipeline
E=docs/experiments/2026-12-15-receive-pipeline
python3 -B "$E/analyze.py" sweep finish nodes stock
cmp "$D/audit/samples.csv" "$E/samples.csv"
cmp "$D/audit/evidence.json" "$E/evidence.json"
cmp "$D/audit/results.md" "$E/results.md"
```

为新实验固定提交、比对 GitHub 及两端的完整 SHA，分别在两端项目根构建并记录身份。程序安装后须双方核对 .id，测试脚本再次读取各文件并验证其 SHA-256。两端安装根路径应一致。历史版本只使用已保存且已核验的安装目录，避免覆盖已有成果。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-15-receive-pipeline
v=$(git rev-parse --short=9 HEAD)
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j 16 --target cpnetflux cpnetflux-server cpnetflux-client cpnetflux-file-server cpnetflux-file-client cpnetflux-file-download-client cpnetflux-tree-upload-client cpnetflux-tree-download-client cpnetflux-auth-probe cpnetflux-gridftp-server cpnetflux_unit_tests cpnetflux_mapped_download_fault_shim cpnetflux_framed_socket_tests cpnetflux-v3-memory-bench
cmake --install build --prefix "$D/$v"
(
  git rev-parse HEAD
  grep -E 'CPNETFLUX_.*:BOOL|^CMAKE_BUILD_TYPE|^CMAKE_GENERATOR:' build/CMakeCache.txt
  cd "$D/$v"
  sha256sum bin/cpnetflux{,-gridftp-server,-tree-download-client} share/cpnetflux/build-info.json
) > "$D/$v.id"
ctest --test-dir build -j 6 --output-on-failure -R 'TreeHash|summary_path|MappedFileWindow|TmpfsPagePipeline|StripedDownload|SessionRecordLookup|DownloadManifest|DownloadSession|PersistentSessionTest|AutomaticDownload|automatic_download|direct_receive_smoke|mapped_download|mapped_profile|interrupted_resume|RangeCheckpointBatchTest|PersistentMappedRangeTest|PersistentRangeWriteTest|range_checkpoint_batch_smoke|v3_memory_smoke|DynamicFileQueueTest|TreeTransferOptionsTest|FramedDataSocketTest'
```

仅在需要重新传输时执行以下命令。R1 负责串行控制，R2 通过管理连接运行同一个测试脚本。两端依赖项目内 tools/perf 节点与连接观测模块。以下为复现示例，使用新的批次名称，第一条合并了中断前后的两个阶段。对源文件和目标文件的读取、哈希与删除限于脚本自己创建的临时目录。

```bash
E=docs/experiments/2026-12-15-receive-pipeline
CPNETFLUX_RX_VERSION=6e86d34b3 python3 -Bu "$E/reproduce.py" sweep-02 one:3:cp,f2,f4,f6,f8,auto large:3:cp,f4,auto multi:2:cp,auto
python3 -Bu "$E/reproduce.py" nodes-02 one:4:cp,local,ahead,auto large:3:cp,local,ahead multi:2:cp,local,ahead
python3 -Bu "$E/reproduce.py" stock-02 large:3:old,cp,auto multi:2:cp,auto
python3 -B "$E/analyze.py" sweep-02 nodes-02 stock-02
```

入口脚本已合并版本选择并用 stock 批次验证。sweep、finish、nodes 的原脚本在实验目录中，SHA-256 依次为

```text
8f331e55f20d493e72deb94a5b953623912f75f288d61402ad372d4b176b3047  run.py
048be368009c4d2562bff72fcc4bea4c1e6a41dfcba7c8bf3f0b761df1992f05  pair.py
5ee1d101d9fd4faceeddd6425ddda469ace6e9a5d0cbabee9f7129f1dee17e13  evaluate.py
766a89616bd09114544ae2c8ef3c0bb53f810056d89613d49b362634c4586de0  reproduce.py
```
