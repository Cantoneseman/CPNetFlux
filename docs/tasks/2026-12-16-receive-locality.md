# CPNetFlux V3 接收线程位置和直收基线试验

**继续默认直收。** 线程分组有潜力，但同样启动 24 个候选线程的对照也有类似收益，无法把提升单独归因于按 NUMA 节点选择。预备试探暂不适合常规下载。未达到持续无损 100 Gbps。

## 安装版复验

72dc8346c 的 stock 批次，关闭阶段计时和采样，整进程有效 Gbps 中位。每项单文件三次，八文件两次。R1、R2 分别指 R770-1、R770-2。

|负载与方向|默认直收 cp|启动分组 group|直收后评估 probe|
|---|---:|---:|---:|
|单个 8 GiB，R1 → R2|24.40|30.29|29.18|
|单个 8 GiB，R2 → R1|56.55|56.94|55.23|
|8 × 1 GiB，R1 → R2|50.78|未测|39.17|
|8 × 1 GiB，R2 → R1|78.15|未测|78.94|

- 相对同轮 cp，group 两向速率变化中位为 +12.6% / +0.4%，分别胜 2/3 和 3/3。R2 接收内核秒/GiB 中位从 2.65 降至 2.07，重传段中位均为 3。默认峰值 38.37 Gbps 高于这组所有 group 样本。R1 接收的微小差异不足以判断有稳定提升。group 增加候选线程和启动同步，本批未做 first 和八文件 group 复验。
- probe 单文件两向变化中位为 −2.6% / −0.6%，各胜 1/3。R2 接收时，三组 cp 为 23.00、24.40、38.37，probe 为 22.40、29.18、30.32。各自取中位数与配对比值结论不同。八文件为 −21.5% / +1.0%，分别胜 0/2 与 1/2。R2 接收八文件的重传段中位从 270.5 升到 1,622.5。不能据此认定试探改善了吞吐。
- 共 57 次传输、456 GiB、113 个目标文件，均通过协议和独立 SHA-256 校验、套接字及接口检查，未排除样本。其中有 4 次函数采样、27 次阶段诊断和 26 次普通计时。普通计时有 23 次观测到重传段，10 次出现接收缺缓冲。

## 范围

2026-12-16。输入 857d5a185c1bdd0c5c219904084009bb706b61ec。R770-1 为唯一开发根，R770-2 接收固定提交。沿用[内核热点实验](2026-12-16-receive-hotspots.md)的约束，目标是减少单文件首次分配时的争用，保留八路 TCP、V3 工作租约、正常 CRC32C、检查点、恢复和最终发布。无手工绑核、NUMA 内存设置、网卡参数改动、专用挂载或应用限速。未做磁盘、TLS、原生 verbs、GridFTP 或生产长稳验证。实验开关只有在整进程双向复验稳定提升且可靠性不退化时才可考虑设为默认。

## 先验证线程位置能解释多少差异

R2 的 CPU 分属两个 NUMA 节点，R1 只有一个。使用 [locality.cpp](../experiments/2026-12-16-receive-locality/locality.cpp) 在 R2 对全新 2 GiB 匿名 tmpfs 文件做八路分区写。每轮包含创建文件、启动线程、映射、写入、解映射和线程回收，之后逐块对照确定性内容。探针每 256 KiB 记录一次执行节点。单机测试没有传输、协议校验或完整发布，只作定位。五个模式轮换五次，共 25 次，逐块读回一致。隔离探针的二进制在 R1 编译后核对两端 SHA-256，未用于互传。

|编号|选取方式|中位 Gbps|内核 CPU 秒中位|
|---|---|---:|---:|
|0|普通八线程|57.16|2.26|
|1|24 个候选取前八个|51.13|2.47|
|2|24 个候选优先启动时同节点的八个|58.58|2.20|
|3|尽量每个节点四个，不足时补齐|57.59|2.24|
|4|同模式 2，另加每 4 MiB 同步预备|47.73|2.29|

模式 2 的五次启动和后续执行样本均集中在同一节点，54.67–60.48 Gbps。模式 3 只有一次实现 4+4，22.56 Gbps，其余轮次都未成功分散到两边。模式 0 也出现一次 2+6、27.49 Gbps。分组与速度相关，无法由这一对样本确定固定倍数。普通八线程已有四次接近模式 2 的速度。

### 首次实现与控制组

[faa541fd2](https://github.com/Cantoneseman/CPNetFlux/commit/faa541fd26ada64a7581d1983a1a1b89abfe64f5) 在 include/cpnetflux/core/io/receive_locality.h、tree_transfer_client.cpp 中实现启动时的线程选择。每通道最多创建三个候选，所有候选到达后分配一次，未选中的退出。无额外连接，未迁移任何内存。仅显式开启，适用 Linux 下新建自动明文 TCP 下载的 tmpfs 目标目录，最终文件的映射资格仍用已打开的文件描述符核验。未更改默认直收。persistent_tree_transfer.h/.cpp 在阶段计时时按成功直收帧统计执行节点对应的字节数。接收线程的执行节点可能和页的实际 NUMA 位置不同。

- cp 使用原来的八个通道线程。first 和 group 均生成 24 个候选，分别按创建顺序和按启动节点投票选取八个。两种选择由 CPNETFLUX_RECEIVE_LOCALITY 指定。连接数、数据端口段及接收方式保持相同。
- R2 接收 8 GiB 的 trial-nodes 以三种次序交错三次，cp / first / group 的整进程中位为 23.42 / 29.06 / 27.98 Gbps。接收内核秒/GiB 为 2.76 / 2.18 / 2.29。组内次要节点的直收字节占比中位为 33.33% / 19.64% / 22.61%。first 和 group 的六次启动都在同一节点，传输中约 18% 至 34% 字节却在另一个节点上接收。仅凭启动时的观察无法保证随后的执行位置，group 的成绩也没有超过同样开销的 first 对照。
- perfcycles-nodes 对 R2 的 cp / group 各两轮，仅跟踪接收进程，降权后运行客户端，perf record -F 799 -e cycles:pp -g。按合计样本加权，cp 共 37,182 个样本，group 共 33,611 个样本。shmem_add_to_page_cache 下的 native_queued_spin_lock_slowpath 占比从 31.92% 到 29.60%，配额锁慢路径为 1.94% / 1.65%，缺页及 shmem 相关栈为 85.76% / 84.73%。这些类别重叠，样本比例不能直接折算为墙钟时间。全机网络软中断未覆盖。采样运行耗时不作为普通下载性能。

## 用真实直收作为参照试验页准备

[72dc8346c](https://github.com/Cantoneseman/CPNetFlux/commit/72dc8346ca9b58fc269d1009eb8999bb1abcab18) 在 mapped_file_window、tmpfs_receive_pipeline 的头文件和实现及 persistent_tree_transfer.cpp 中实现 CPNETFLUX_TMPFS_PREPARE=probe。只考虑至少 1 GiB 的新文件且当前允许多个 NUMA 节点。单节点和小文件使用原路径。probe / fixed 使用相同的原始八个接收线程，fixed 仅显式设置已有页准备并发上限 8。两种模式均不搭配 group。probe 复用本次下载的八个页准备线程，进入符合条件的文件就会创建线程，作出判断前没有提交页面任务。创建和回收成本包含在进程耗时中。

1. 每个文件从直接 readv 开始，按 4 MiB 批次记已认证的字节，以累计至少 256 MiB 的有效进度计算起始速度。采样时的首个执行节点和其他节点都至少占 1/8，且速度低于 42 Gbps 时才试用异步页准备。其他情况保持直收。已有在途批次使实际直接接收量略多于阈值。
2. 试用和随后各窗口继续按至少 256 MiB 评估。相对初始速率提升不足 5%，或批次页准备 CPU 超过 1.6 秒/GiB，或接收乱序增量达到 1,024 且速度提升不足 20%，任一条件均停止。tcpi_rcv_ooopack 仅是本地压力信号，另核对实际发送端重传和缺缓冲。阈值为实验假设，CPU 与乱序为区间批次估算，首尾在途批次会跨越测量边界。
3. 已经提交的页面任务仍回收，后续范围不再入队。每次映射不超过 64 MiB，每通道至多一个尚未回收的任务，不做二次复制。阶段计时核对 baseline_bytes + bytes + bypass_bytes 等于接收字节，文件尾不越界。没有阶段计时的 stock 批次不推测内部触发次数。

### 试探是否生效

在 probe 和追加的 repeat-nodes 诊断中，R2 接收的五次 probe 各有 284 MiB 首段直收，包含决策时在途批次。四次没有提交预备任务。其中三次初段速率达 42.86–47.11 Gbps，整进程却只有 27.60–30.38 Gbps。另一轮起始 34.07 Gbps，未满足分布条件。仅 repeat-nodes 的第 2 轮试用准备，直收估算 29.99 Gbps，随后经过两个观察窗口，合计准备 532 MiB，再绕过 7,376 MiB。整进程 23.26 Gbps，配对默认为 30.79 Gbps。阶段计时下的 R1 两次 probe 均跳过，符合单节点条件。诊断窗口是有效批次速率，和整进程速度的差异含启动、退出与阶段成本，不能直接解读成后半段降幅。

诊断 probe 批次中，固定八路准备使 R2 接收的中位从 24.95 到 36.30 Gbps，重传段从 10 到 1,379。R1 接收从 54.93 到 51.63 Gbps，重传段从 173 到 8,079.5。每组仅两次。预备工作在部分条件下能提高速度，同时增加缺缓冲或重传的风险。此处不能与关闭诊断的 stock 批次混算。

## 复核方法和限制

- 在 R1 / R2 的 192.168.100.1 / 192.168.100.2 间走 eno17095np0。两端显式绑定，管理走 SSH。仅为传输实验启动单独的 CPNetFlux 服务。V3 明文 TCP、八数据通道、256 KiB DATA、CRC32C、verified_chunks、关闭压缩及重读。每次使用相同确定性源和新建文件，整进程从启动客户端到返回，含连接、线程、分配、校验、提交及退出，计算有效 Gbps。服务启动、生成源和传完后的独立逐文件 SHA-256 另计。stock 仅 cp 为无实验开关。复验安装在独立前缀，不修改现有部署。
- 两端普通 /dev/shm 仍含 usrquota。MTU 1500、收发 Ring 1024、Combined 32 / 63、cubic。记录项每批首尾一致，不能证明历史设置已恢复或是出厂默认。另有其他任务间歇使用同一链路，实验脚本不干预，等待空闲再发起。每批校验版本配置、双端路由、8 个数据套接字及配对、ACK 与接收字节、网卡及换出计数。出现额外流、连接不匹配、物理丢弃或错误、换出、正向接口字节不在有效载荷 100%–110%、反向超过 2% 等情况排除并保留原始行。少量交叠仍有可能。保留 TCP 重传和 rx_out_of_buffer，不能以哈希正确推断无损。
- R1 先执行 CMake 与相关 CTest 后明确文件提交推送，再由 R2 快进到同一提交。两机同一 RelWithDebInfo 缓存配置，安装并比较三个程序及 build-info.json 的 SHA-256。第一版各 270/270，第二版各 273/273。包含 tests/unit/mapped_file_window_test.cpp 和 tools/test/run_cpnetflux_automatic_download.py 的分配、退出、边界、故障注入、恢复与哈希测试。两个代码提交的远端回读记录见实验目录 *.remote。最终报告另行提交。
- [逐轮原始指标](../experiments/2026-12-16-receive-locality/samples.csv)、[汇总表](../experiments/2026-12-16-receive-locality/results.md)、[采样计数](../experiments/2026-12-16-receive-locality/profiles.csv)、[环境与版本证据](../experiments/2026-12-16-receive-locality/evidence.json)、[本地探针输出](../experiments/2026-12-16-receive-locality/node2.csv)。src 为发送端，large 为一个 8 GiB 文件，multi 为八个 1 GiB 文件。百分比变化取同批、同方向、同负载、同轮相对 cp 的速率比减一再取中位。不同批次不混合。
- 两端原始证据在 /home/Su/experiments/CPNetFlux/2026-12-16-receive-locality。R1 保留 scope.md、rx-* JSON、脚本、.id 和测试日志，原始 perf 文件保留在 R2。复验时先确认两端固定提交、编译选项、安装目录和对应的 .id。使用新名字，按顺序执行，避免覆盖原始目录。下面是本轮使用的命令，已有证据可从最后两行复核，使用 Python 3.11+，不使用 -O。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-16-receive-locality
E=docs/experiments/2026-12-16-receive-locality
v=$(git rev-parse --short=9 HEAD)
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j 16 --target cpnetflux cpnetflux-server cpnetflux-client cpnetflux-file-server cpnetflux-file-client cpnetflux-file-download-client cpnetflux-tree-upload-client cpnetflux-tree-download-client cpnetflux-auth-probe cpnetflux-gridftp-server cpnetflux_unit_tests cpnetflux_mapped_download_fault_shim cpnetflux_framed_socket_tests cpnetflux-v3-memory-bench
cmake --install build --prefix "$D/$v"
ctest --test-dir build -j 6 --output-on-failure -R 'ReceiveLocality|TreeHash|summary_path|MappedFileWindow|TmpfsPagePipeline|StripedDownload|SessionRecordLookup|DownloadManifest|DownloadSession|PersistentSessionTest|AutomaticDownload|automatic_download|direct_receive_smoke|mapped_download|mapped_profile|interrupted_resume|RangeCheckpointBatchTest|PersistentMappedRangeTest|PersistentRangeWriteTest|range_checkpoint_batch_smoke|v3_memory_smoke|DynamicFileQueueTest|TreeTransferOptionsTest|FramedDataSocketTest'
g++ -O3 -std=c++20 -pthread "$E/locality.cpp" -o "$D/locality"
CPNETFLUX_RX_VERSION=faa541fd2 python3 -Bu "$E/reproduce.py" trial-nodes large:3:cp,group,first
CPNETFLUX_RX_VERSION=faa541fd2 python3 -Bu "$E/reproduce.py" perfcycles-nodes large:2:cp,group
CPNETFLUX_RX_VERSION=72dc8346c python3 -Bu "$E/reproduce.py" probe large:2:cp,probe,fixed
CPNETFLUX_RX_VERSION=72dc8346c python3 -Bu "$E/reproduce.py" stock large:3:cp,probe,group multi:2:cp,probe
CPNETFLUX_RX_VERSION=72dc8346c python3 -Bu "$E/reproduce.py" repeat-nodes large:3:cp,probe
python3 -B "$E/collect.py" perfcycles-nodes
python3 -B "$E/analyze.py" trial-nodes perfcycles-nodes probe stock repeat-nodes
```

## 后续交接

优先比较同样同步启动的 8 线程、24 选前 8 与 24 选同节点三组，补齐八文件和快方向的控制组。把执行节点分布、等页、内核 CPU 和认证字节按固定窗口连续记录，避免只用首段推断整份文件。当前 probe 仅按文件决策，八个文件可能各自触发，下一版应试验按下载共享准备预算，并检查增加启动同步与线程的成本。继续以关闭诊断、两向配对和独立校验作为默认值依据。
