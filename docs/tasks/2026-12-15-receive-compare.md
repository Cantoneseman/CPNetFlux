# R770 接收端优化与 GridFTP 对照

2026-12-15。范围为普通安装的 CPNetFlux V3 明文 TCP 下载、全新 tmpfs 文件、真实发布和完整客户端耗时。比较基线、当前版本及同机 Globus GridFTP，同时分离小文件优化的影响。目标是提高真实接收路径吞吐并验证正确性。未测磁盘落盘、TLS 吞吐、原生 verbs、长期压力或生产准入。研究边界见 [RESEARCH_BASELINE](../RESEARCH_BASELINE.md)。

- [本轮主矩阵、连接与资源](../experiments/2026-12-15-receive-compare/README.md) 和 [逐次 CSV](../experiments/2026-12-15-receive-compare/samples.csv)
- [最终版 1 GiB 单独配对复验](../experiments/2026-12-15-receive-compare/repeat/README.md) 和 [逐次 CSV](../experiments/2026-12-15-receive-compare/repeat/samples.csv)
- [候选版的全流数对照](../experiments/2026-12-15-receive-compare/sweep/README.md) 和 [逐次 CSV](../experiments/2026-12-15-receive-compare/sweep/samples.csv)
- [同版开关拆分和独立复验](../experiments/2026-12-15-receive-compare/changes/README.md) 和 [逐次 CSV](../experiments/2026-12-15-receive-compare/changes/samples.csv)
- [路径修正前的完整对照](../experiments/2026-12-15-receive-compare/intermediate/README.md) 和 [逐次 CSV](../experiments/2026-12-15-receive-compare/intermediate/samples.csv)

## 结果与解释

最终实现为 5e03d98c9，基线为 2efa6acb1。主矩阵 7 种负载 × 2 个方向，各配置交错 3 次，共 168 次、402.586 GiB、46,566 个目标文件实例。所有文件独立 SHA-256 匹配，没有排除样本。5 批共 788 次全部校验一致，含 4 次有物理丢弃的历史样本。目录与临时凭据均已清理。[程序、配置、版本及证据指纹](../experiments/2026-12-15-receive-compare/evidence.json) 可回查。下表均为中位数，R1→R2 在前，单位 Gbps。GridFTP 取本轮对应方向和工作集已测最优组。

|负载|旧 CP|最终 CP|GridFTP|最终 CP 对旧 CP|最终 CP / GridFTP|
|---|---:|---:|---:|---:|---:|
|1 × 8 GiB|23.90 / 57.43|27.12 / 56.40|16.76 / 19.67|+13.4% / −1.8%|1.62 / 2.87|
|8 × 1 GiB|45.69 / 74.15|42.49 / 80.21|30.08 / 44.50|−7.0% / +8.2%|1.41 / 1.80|
|1 × 1 GiB|39.27 / 47.62|24.14 / 44.69|9.88 / 13.53|−38.5% / −6.1%|2.44 / 3.30|
|16 × 64 MiB|51.52 / 71.22|52.05 / 75.80|11.37 / 12.70|+1.0% / +6.4%|4.58 / 5.97|
|255 个混合文件|23.47 / 50.65|23.62 / 50.77|11.82 / 12.26|+0.6% / +0.2%|2.00 / 4.14|
|256 × 64 KiB|1.520 / 1.559|1.871 / 2.006|0.241 / 0.254|+23.1% / +28.7%|7.76 / 7.91|
|1024 × 4 KiB|0.141 / 0.157|0.254 / 0.275|0.051 / 0.053|+80.2% / +74.9%|5.01 / 5.20|

- 最明确的优化收益出现在请求 JSON 摘要的小文件任务。4 KiB 文件每秒由 4,297 / 4,795 提到 7,745 / 8,388，树摘要由 125.7 / 108.4 毫秒降至 17.2 / 15.7。64 KiB 文件每秒由 2,899 / 2,974 提到 3,568 / 3,827。
- 主矩阵正向单个 1 GiB 有明显回退，三轮新版均慢于旧版。接收进程系统 CPU 秒中位由约 1.37 到 2.49。另起 8 对同版复验，正向 20.96 到 21.23，反向 44.11 到 44.50 Gbps，按同轮比值的变化中位为 +1.9% / +2.6%，分别 4/8 与 6/8 对新版更快。正向复验中一次新版仅 13.33 Gbps，系统 CPU 4.39 秒。保留回退及异常，不把追加复验解释为已消除波动。
- 单个 8 GiB 接收端约 211 万次轻微缺页，接近 8 GiB 的 209.7 万个 4 KiB 页。新版客户端系统 CPU 18.50 / 8.29 秒，接收窗口受限占发送忙时 99.7% / 99.6%。换成等总量 8 个文件后系统 CPU 为 12.01 / 5.91 秒。结合本地首次写入与内存对照，优先怀疑同一 tmpfs 文件首次分配和多线程写入争用。没有内核栈级证据证明某一把锁或 NUMA 放置是唯一原因。
- CP 吞吐优势伴随资源代价。单个 8 GiB，双端合计 CPU 秒/GiB 中位 CP 3.06 / 1.86，GridFTP 单流 1.45 / 1.07。将目标独立 SHA-256 也算进任务时间，CP 为 8.16 / 10.16，GridFTP 为 6.59 / 7.61 Gbps。用户额外要求独立复核时应参考后一项。
- 单个 8 GiB 的 CP 各三轮合计重传 8 / 3 段，OOB 均为 0。8 × 1 GiB 为 942 / 2452 段，OOB 934 / 2441，同一工作集最快 GridFTP 配置分别为 1 / 4 流，两方向各三轮均未观测到重传或 OOB。CP 的 80.21 Gbps 是 0.857 秒短传输的中位值。此前[同口 16 流裸 TCP](2026-12-15-r770-v3-tcp100.md)约 94.10 / 94.09 Gbps，也有重传。最好的 CP 方向约达到该参考的 85%，尚未实现双向持续无损饱和。

下一步聚焦 R2 单文件 1 GiB 与 8 GiB。先将轻微缺页、每通道系统 CPU、页所在 NUMA 节点、首写延迟和窗口受限时间对应到同一批映射窗口。再在不绑定 CPU、不改系统、保留新文件分配时间的条件下测试每文件限制同时首次写入的窗口数，与现有八通道直接接收交错比较。若只把成本移到准备阶段、增加重传或损害多文件，则不进入默认配置。

## 为什么此前内存成绩升得很快

[此前内存实验](2026-12-15-r770-v3-memory-path-result.md)测发送端传输区间。mm 源直接借用内存，收端提前触碰匿名页，仍执行 V3 工作租约、分段覆盖与 CRC32C，省去文件分配、检查点与发布。8 GiB 八路的两次发送侧读数为 81.95、76.20 和反向 91.13、83.56 Gbps。另一次 cross-8g 正向收端准备 4.954 秒，传输 0.781 秒，事后 SHA-256 4.994 秒，仅传输区间约 88 Gbps。首次触页计入传输的 cold 正向曾测得 52.69 Gbps。切换为内存源、真实文件目标只剩 23.96–25.37 / 54.85–55.70 Gbps，与文件到文件接近。

同路径最明显的单项证据来自通道数。对旧的 lane1-8g 和 lane8-8g/results.jsonl，内存一流 18.67 / 29.07，八流中位 79.07 / 87.34 Gbps，真实文件一流 12.54 / 14.45，八流中位 23.60 / 57.75 Gbps。每方向一流 1 次、八流 2 次，随通道数改变也会变化的分段数使这个对照只能估算量级。[此前普通安装](2026-12-15-r770-stock-tcp.md)的单流旧入口还使用 65532 字节帧与完成后复读。自动入口上限 8 流、256 KiB 帧、1 MiB 块、分段检查点批量上限 256 块，保留定时与关闭保存，完成时复用已校验块。多大文件轮转分配，避免所有通道都写同一文件。符合条件时 readv 直接把内容送入 tmpfs 暂存文件每通道至多 64 MiB 的映射，校验和租约通过后登记。这些是本轮新旧 CP 共同具备的能力。批量保存可能增加崩溃后需要补传的范围。

## 软件改动与验证

输入为 2efa6acb18bc5853030f5cd21c58260962f5cca4。预先写入的范围、排除项、验收条件和追加目标位于 R1 实验目录的 scope.md。

1. 09424d81a6b0c27bbbf653b12e22fc0cfa5e409b 修改 download_session.h/.cpp、persistent_tree_transfer.cpp 和 session_record_lookup_test.cpp。原来不同通道交错提交低偏移时，即使块 ID 全新也扫描旧记录。现在对高于历史最大 ID 的正常新块直接由 RangeList 验证区间，仍拒绝相同偏移重叠。旧 ID 保留重放和校验冲突检查。检查点只排序新增后缀并按需归并，恢复剔除记录时清除有序前缀标记。对至少 512 MiB、1 MiB 块、批量 CRC32C 的自动下载启用有界记录编码缓存，每文件上限 8192 项，提交即释放。构造 8192 块交错偏移的单测，旧版检查 29,352,939 条候选记录，新版 0，覆盖重叠、恢复和校验冲突。这个数字仅代表该测试的查找次数。
2. bfc5d7b5f81981451cbdd273e6e45d8235329e8e 修改 persistent_tree_transfer.cpp 与 run_cpnetflux_automatic_download.py。自动整文件能放入一个 DATA 帧时在所属通道直接执行，不逐文件创建并等待写线程。保留显式执行策略、独立线程池、写批次和大文件路径。测试空文件、262144 和 262145 字节、映射失败不发布、恢复和 SHA。该中间版本首轮 256 × 64 KiB 双向整进程吞吐下降 16.9% / 15.2%。观察到树摘要中位从 27.1 / 25.6 毫秒上升至 46.8 / 40.3 毫秒。单凭这轮无法将下降归因于线程。
3. ad756557598b846d05d8adba70c402ec03c72fe4 修改 tree_transfer_client.cpp 与同一自动入口测试。目录摘要原来在排序比较中反复调用 filesystem::relative。仅自动下载默认使用已存在的 cached 模式，复用枚举时已解析的相对名。仍复读小文件并计算同一树 CRC32C，保留符号链接和非常规文件拒绝、显式选择、手工入口和上传行为。达到 128 MiB 阈值的完整覆盖仍走 verified_chunks。小文件使用 --json-summary 才有这部分收益。测试原排序、缓存、嵌套名、空文件、空格及相同摘要。另有独立树摘要参考与错误测试。

### 没有采用的方案

本地 tmpfs 单文件 1 GiB、8 路、64 MiB 窗口、4 MiB 批次的同脚本初筛中，R2 直接首次写入为 24.31 / 23.19 Gbps，先 MADV_POPULATE_WRITE 再写为 22.00 / 22.13。R1 对应 60.07 / 58.23 与 52.81 / 53.11。多种并发和窗口下波动明显。这些数据来自 R1-probe2.log 与 R2-probe2.log，使用 ctypes 的并行复制，未把最初受 Python 串行复制影响的预试验当作依据。预触成本必须计入。另对 file_dual 和 parallel 做了诊断试跑，切换也改变接收方式且出现共线流量，不能用于定量归因。本轮未把预分配、绑核、手工缓冲或限速加进默认路径。
4. 5e03d98c9a4c4ebb008291b71413e40faaf5b396 按开关实验恢复普通小文件的写线程策略，取消 bfc5d7b 的自动同步执行，保留其临界长度用例、所有明确配置选项、路径缓存与大文件分块优化。远端读回 .remote 和源码吻合。没有把实验性调度留给默认用户。

### 同版归因

ad7565575 上按两种接收方式和两种摘要路径组成四组，各方向各 6 轮交错。保留写线程时，相对路径缓存使 4 KiB 负载的配对速率中位提高 77.1% / 77.5%，64 KiB 负载提高 25.1% / 28.0%，合计 24 对全都提高。路径已缓存时，取消写线程的 4 KiB 配对中位变化为 −12.7% / +1.6%，64 KiB 为 −1.9% / −3.9%。前者慢方向 6 次全部下降。这是保留缓存、撤掉单帧同步默认策略的依据。

候选版全流数矩阵包含 264 次校验成功的传输，未排除样本。曾测得正向 8 GiB 单文件 25.16 到 30.66 Gbps。同一候选的独立复验变成 24.88 到 24.06 Gbps。该矩阵中正向 1 GiB 和混合文件分别下降 10.2% 和 18.2%，独立复验分别为 28.31 到 30.58、24.17 到 23.65 Gbps。样本量和波动都不支持外推稳定增益或稳定退化。每个数据集单独列出重复值，数学上不合并候选和最终版本。

中间版 rx-final 共 168 次，排除 2 次 mid 反向的接收物理丢弃。rx-changes 共 156 次，排除 2 次反向 mix 物理丢弃。它们不涉及小文件开关的同轮配对。排除样本在各自 CSV 中保留，主矩阵不使用上述批次补数。

## 可比性与服务器条件

- R1 和 R2 分别为 R770-1 和 R770-2，箭头指有效文件流向。双机 Xeon 6515P，Linux 7.0.0-44-generic。R1 一插槽一 NUMA 节点、32 逻辑 CPU，R2 两插槽两 NUMA 节点、64 逻辑 CPU。直连 eno17095np0 均在节点 0。现状为 MTU 1500、RX/TX Ring 均 1024、组合队列数分别 32 和 63、拥塞控制 cubic。两机 tcp_rmem 上限 33554432、tcp_wmem 上限 4194304，普通 /dev/shm 的 shmem_enabled 为 never。以上为观测事实，不能仅凭拓扑断定慢的原因。
- 控制与数据均指定 192.168.100.1 和 192.168.100.2。各版本在两端分别同提交、同构建选项和同程序摘要。CP 使用独立前缀的只读服务及 cpnetflux download，显式 local bind，清空调优环境，无压缩、无显式限速、无人为接收缓冲区。根据运行摘要确认自动 8 条数据连接、V3 工作路径、TCP、CRC32C 和全部文件完成。控制与数据均明文，匿名模式仅供隔离环境。CP 的服务目标名沿用仓库现有名称，外部对照使用的是 Globus 程序。
- Globus GridFTP server 13.28-1、globus-gass-copy-progs 10.13-2build3。使用 R1 的 globus-url-copy 第三方传输、双端临时受限服务和隔离信任。每批重新生成并验证 6 小时 RFC GSI 代理，每次要求剩余时间大于 600 秒。核对两端 230、DCAU N 和 226，失败不计速度。使用 -dbg -fast -nodcau -bs 262144，数据明文，候选全流数矩阵每方向每负载测试 -p 1、4、8。目录统一 -r -cd -cc 4。候选单文件另有四流 -tcp-bs 1048576，属于 GridFTP 应用参数。最后一次提交只影响单帧整文件的执行。正式重测 tiny、small、mix 保留三种流数，其余按上轮双向最快配置的并集，large、one、mid 请求 1 流，multi 请求 1、4 流。各轮在已测配置内取中位数最高者，全部条件和离散程度保留。-p 是每文件请求值，目录并发时总连接数可以更多。小文件、短任务对启动、认证、目录列表、JSON 和发布成本尤其敏感。协议保障、控制端位置和服务角色不等价，不能从倍数推断纯数据面效率、单核效率或同等安全级别下的排名。
- 两端独立生成同名同内容的非稀疏源，较大文件为确定性的 AES-CTR 测试字节流，较小文件使用 SHAKE256。每次新建空目录、无预热目标文件、无预分配。混合负载为 1 × 512 MiB、126 × 4 MiB、128 × 64 KiB，共 255 个文件合计 1 GiB。未测深目录、空目录复制或 WAN。先验空间与内存，主测开始时可用 tmpfs 约 60.6 / 30.8 GiB。仅清理本任务隔离目录、临时服务和密钥，不接管原有服务。
- 用单调时钟测从启动客户端到客户端完成并退出，含握手、CRC、适用的检查点、文件发布和 CP 的 JSON 摘要。两边均不计建源、启动常驻服务、生成凭据或独立 SHA-256。逐个验证目标文件名、文件类型、长度与 SHA-256，CP 附属元数据另计。两端源哈希列表一致，且同一负载各次 CP 树 CRC 一致。另列加上目标复核时间的有效吞吐。文件吞吐按源有效字节乘 8 除以秒数和十亿，不以接口总字节作分子。
- 各负载按方向分组，轮次交替正序、逆序，正式比较每配置 3 次，全流数候选每配置 3 或 4 次，不取单次峰值。双机同一时刻仅有一项本任务传输。每次先查直连空闲，保存两端接口和 TCP 销毁事件。合计发送确认字节和接收字节各自须在源字节和源字节的 104% 加每文件 512 字节之间，容许帧和列表开销。控制连接另计。核对数据端点与反向事件一一对应。反向目录还含发往 R1 控制客户端临时端口的一组短列表连接，按每文件 256 字节加 1024 字节限制，并保留其开销。混入无关数据流、缺少事件、物理错误/丢弃或换出另列，保留其逐次数据。没有按重传、OOB 或速度挑选样本。OOB 与 rx_missed_errors 等可能重合，不可相加估算丢包数。
- 主机 CPU 为同一窗口内 /proc/stat 两端的活动增量，含软中断和背景进程。与精确进程归因不同，短任务更受采样开销影响。每次采集约多 85 毫秒等待连接回收。CPU 秒允许超过墙钟。切换、轻微缺页和进程 CPU 仅适合 CP 接收端的纵向比较。窗口受限取连接累计受限时间与累计忙时之比，表明发送曾受接收端制约，不能直接当作能消除的时间。
- 各批起止对比路由、链路、驱动、Ring、队列、卸载、中断合并、RSS 表、qdisc、所列 TCP 参数和 tmpfs 挂载。未设置 MTU、网络队列、CPU 亲和、RSS、系统缓冲或特殊大页。快照相同仅证明记录项首尾一致。没有恢复或证明出厂默认，也没有证明链路在每个测量时刻完全无争用。本次结论仅限两台机器当前配置。

## 验收、复现和交接

原始目录 D 为 /home/Su/experiments/CPNetFlux/2026-12-15-receive-compare，权威项目根为 /home/Su/projects/CPNetFlux。R1 的 rx-accepted 为本轮主矩阵，rx-confirm 为候选全流数矩阵，rx-changes 是独立开关与复验，rx-repeat 为 1 GiB 单文件追加核验，rx-final 为中间版本历史名。各自保留版本、空间、起止快照、逐次原始结果、源和目标摘要、路由、两端计数与临时凭据清理状态。仓库只收脚本和无凭据统计。早期 rx-check1 和 rx-screen1 仅排查流程。rx-main1 在混合文件时临时服务被动端口绑定失败，未当作成绩。将实验服务的可用被动端口从每端 25 个扩到 1024 个后重新执行。rx-main2 是较早的 09424d81a，保留原始记录，不混入主表。

R1 的 before.test、small-red、path-red 记录三处变更前的目标测试失败。前两阶段相关 237 项各通过。路径变更版 R1 的 path.ctest 与 R2 的 ad7565575.ctest 各通过 250 项，含独立 CRC 参考。恢复原调度前的 queued-red 按预期失败，变更后 R1 的 queued.ctest 与 R2 的 5e03d98c9.ctest 各通过 249 项，沿用路径变更版的独立 CRC 参考结果，以下命令为 249 项。配置 Ninja RelWithDebInfo，测试、io_uring、ISA-L、TLS 与 RDMA 构建开关开启，桌面和跨域测试关闭。仅启用构建能力不代表运行时使用该传输。按 9 位 SHA 为前缀在两端执行以下构建与回归。安装前确保对应版本已同步且跟踪文件无差异。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-15-receive-compare
v=$(git rev-parse --short=9 HEAD)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCPNETFLUX_ENABLE_IO_URING=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j 16 --target cpnetflux cpnetflux-server cpnetflux-client cpnetflux-file-server cpnetflux-file-client cpnetflux-file-download-client cpnetflux-tree-upload-client cpnetflux-tree-download-client cpnetflux-auth-probe cpnetflux-gridftp-server cpnetflux_unit_tests cpnetflux_mapped_download_fault_shim cpnetflux_framed_socket_tests cpnetflux-v3-memory-bench
cmake --install build --prefix "$D/$v"
ctest --test-dir build -j 6 --output-on-failure -R 'TreeHash|summary_path|StripedDownload|SessionRecordLookup|DownloadManifest|DownloadSession|PersistentSessionTest|AutomaticDownload|automatic_download|direct_receive_smoke|mapped_download|mapped_profile|interrupted_resume|RangeCheckpointBatchTest|PersistentMappedRangeTest|PersistentRangeWriteTest|range_checkpoint_batch_smoke|v3_memory_smoke|DynamicFileQueueTest|TreeTransferOptionsTest|FramedDataSocketTest'
```

生成 D 下对应的 v.id。首行为完整提交，接下去按下列命令写入构建条件、三套程序和版本文件的 SHA-256。两端核对，每个旧版本的安装前缀均在该提交被两端同步构建时生成。新旧主测的身份文件 SHA-256 分别为 2fe85236e93fa6b5fcf491b32fd8449013fa05fe94bc3f92625af3658accfb46 与 933d18bc8c593a40ce060b2b94d3c05f471b1b3491253f9944db87dca1905c79。四次代码提交均已推送 GitHub 分支 codex/V3-GRIDFTP-OPTIMIZED-RERUN-01。在 R1 的 D 下保存每次推送后的短 SHA.remote 回读，收尾提交另存同目录。

```bash
(
  git rev-parse HEAD
  grep -E 'CPNETFLUX_.*:BOOL|^CMAKE_BUILD_TYPE|^CMAKE_GENERATOR:' build/CMakeCache.txt
  cd "$D/$v"
  sha256sum bin/cpnetflux{,-gridftp-server,-tree-download-client} share/cpnetflux/build-info.json
) > "$D/$v.id"
```

从 R1 项目根执行，依赖现有 tools/perf 中的双机节点、GSI 凭据生成和 TCP 观测模块。四个实验脚本在报告中合并为 reproduce.py，保留同样的负载组合，按批次映射提交。分析脚本直接读取 R1 上的历史 JSON，每个 CSV 的 raw_sha256 对应单次证据文件。只复核证据时执行以下五条分析命令。

```bash
E=docs/experiments/2026-12-15-receive-compare
python3 -B "$E/analyze.py" final
python3 -B "$E/analyze.py" confirm
python3 -B "$E/analyze.py" changes
python3 -B "$E/analyze.py" accepted
python3 -B "$E/analyze.py" repeat
```

需要新测时选未使用的 RUN_NAME，在两端已固定同版本、同配置、相同二进制和前缀的前提下，从 R1 启动。例如以下为正式矩阵复现，启动的临时服务仅供测试。请勿在共享直连口繁忙时复跑。其他批次用对应的 final、confirm、changes 或 repeat 及独立新名称。历史分析脚本会检查每批总数与身份记录。

```bash
python3 -Bu "$E/reproduce.py" accepted repeat-01
python3 -B "$E/analyze.py" repeat-01
```

合并版统一了入口选择、批次名、失败清理与校验，删去未使用的诊断分支。归档合并版单独做静态检查、批次映射和重名保护测试，性能数字来自 D 下按批次运行的脚本。原始脚本 SHA-256 如下。

|批次|入口|SHA-256|
|---|---|---|
|final|run.py|97cb872d9c29f5760d16cc4f2763284e091afc52f8db6bb86f85c8e445a95b88|
|confirm|compare.py|842f52e143158abdf0c90a9c2d4566c43d77fd847ac4e2fe0823719b65964eb7|
|changes|changes.py|78c7eaf353ab5ebd1aa210329d454591e47b48d1b0fb3936e5fb0d84d466a17e|
|accepted、repeat|accepted.py|d5d09badba4810a7316a9550098fd5a16899fc7fc12445756b1f6ee78d3ab62b|
