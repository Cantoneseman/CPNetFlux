# CPNetFlux 接收端瓶颈的论文机制与下一轮设计

日期为 2026-12-16  
代码输入为 dcaa6998254c9f30d689d6f4c6085a0246acb55d  
研究范围涵盖接收端页分配、NUMA 执行位置、TCP 接收调度和反压。本文只做文献到实现的设计映射，不改源码、不改系统参数、不把论文中的峰值数字外推到 R770。

## 结论

近期最有希望的组合是保留已经验证的 NUMA 感知接收线程交接，同时研究 **shmem 大 folio 能否减少首次写入的元数据工作**，并单独量清楚它带来的网络接收代价。422 万次 minor fault 对 16 GiB 数据来说大致对应 4 KiB 页的数量级，首先是 tmpfs 首次触页的正常现象。不能期待在用户态简单删除这些 fault。若能在不改变系统配置、不增加完整数据复制的条件下，让 shmem 以较大 folio 分配，可能同时减少小页、页表和页缓存索引操作。R770 当前 THP 策略令这一机制不能直接假定有效，必须先验证内核实际行为。

有两条已有证据应约束设计。第一，R2 收 16 GiB 的 5 个有效普通配对中，自动路径从 24.38 提至 42.50 Gbps 中位数，接收内核 CPU 从 2.62 降至 1.40 核秒/GiB，10/10 配对提速。第二，重传和接收网卡缓冲计数也上升。接下来须同时优化线程交接和检查 TCP/网卡反馈，不能只看平均吞吐。

已有实验也说明，把文件改写成多个临时文件再合并不划算。2 GiB 探针测得 R2 的写入加合并有效速度 16.29 Gbps，对照同文件八路写入 55.28 Gbps。先不接入这条设计。

## 论文与可迁移机制

| 文献 | 文献机制 | 对 CPNetFlux 的启发 | 适用边界 |
|---|---|---|---|
| Zheng、Burns、Szalay，*A Parallel Page Cache: IOPS and Caching for Multicore Systems*，HotStorage 2012 | 将页缓存元数据分散到独立小集合，并按 NUMA 节点分区。 | 同一 inode/address_space 的集中索引可能成为多线程首次插页热点。大 folio、执行位置和降低同一页缓存索引更新成本值得先量。 | 论文原型是替代页缓存设计，强调高随机 IOPS和页面换入换出。把它搬进 CP 用户态会绕开 Linux 文件语义。R770 的整文件分片加复制合并已经慢很多，不能照搬“多缓存分区”结果。 |
| Jung 等，*Pay Migration Tax to Homeland: Anchor-based Scalable Reference Counting for Multicores*，FAST 2019 | 将共享引用计数改为分核计数与锚计数，降低引用计数本身的缓存一致性竞争。 | 提醒页缓存和文件系统里有可分散的共享计数开销。 | 与当前 native_queued_spin_lock_slowpath → shmem_add_to_page_cache 栈不同。PAYGO 优化 refcount，不能据此推断它会消除 shmem 插入新页时的锁。它需要内核补丁，暂不作为 CP 应用层设计。 |
| Linux 内核 THP 文档及 shmem 大 folio 实现 | tmpfs/shmem 可以使用 THP 或多大小 folio。2 MiB folio 有机会让一次缺页覆盖更多字节，降低小页和页表开销。 | 优先检查“每 4 KiB fault”是否能通过更大 shmem folio 改变，并记录 ShmemPmdMapped、大 folio、缺页数、锁栈和全传输时间。 | R1、R2 都报告 shmem_enabled=[never]，2 MiB 为 [inherit]，/dev/shm 没有 huge= 选项，当前 ShmemHugePages 与 ShmemPmdMapped 都为零。不能写系统 sysfs 或重挂载来制造收益。用户态 MADV_HUGEPAGE 是否能影响此配置需要实测。MADV_COLLAPSE 可忽略 never，但通常处理已经映射的页，而且有同步分配、复制和压实成本，不能预称它减少正在传输时的首次 fault。 |
| Gao 等，*Scalable and Effective Page-table and TLB Management on NUMA Systems*，USENIX ATC 2024（numaPTE） | 按实际访问节点懒惰复制部分页表，减少远端页表访问和不必要的 TLB shootdown。 | 页表可能是大规模 mmap 后的第二层成本。若改进后仍受限，可在 R770 上补采 page-walk / DTLB miss 和页表相关栈。 | 该实现修改 Linux 内核。现有 CP 证据直接指向 shmem 分配和锁。没有测到页表成本前，不值得追内核级页表复制。 |
| Belay 等，*The IX Operating System*，TOCS 2016 | run-to-completion，避免阶段间队列，并在拥塞时才做有上限的批处理，并让每个流保持队列和状态局部。 | 保持每条 TCP socket 同时只有一个 reader。试验较大的 V3 帧和较粗的 NUMA 检查间隔，批次有明确上限，绝不为了凑批主动等待。 | IX 使用专用 dataplane 核、RSS 队列和用户态网络栈。CP 仍用 Linux TCP。应用按 DATA 帧合批不能替代或控制内核 GRO。 |
| Menon、Zwaenepoel，*Optimizing TCP Receive Performance*，USENIX ATC 2008 | 软件接收聚合减少每个 TCP packet 的处理次数。论文强调接收端 per-packet 工作可能超过 per-byte 复制。 | V3 可单独测 256 KiB、512 KiB、1 MiB 等 DATA 帧，观察 syscall、CRC、帧头与吞吐成本。已有大帧作为基准，改一项参数。 | 论文改 Linux TCP 接收栈与 ACK 生成。应用层帧变大不会减少内核处理线上 TCP segment 的次数。CP 当前 perf 中网络栈样本远低于 shmem 和锁，帧大小属次序优化。 |
| Geng 等，*JUGGLER: A Practical Reordering Resilient Network Stack for Datacenters*，EuroSys 2016 | 在 GRO 前恢复 TCP 包顺序，避免乱序破坏聚合并被误判为丢包。 | 线程交接可以移动同一 socket 的软件接收任务，但继续保持单 reader、单连接的 TCP 顺序语义。不要把一个 TCP 流拆到多个独立读者或对包重排。每轮同时记录重传与 rx_out_of_buffer 计数。 | JUGGLER 修改内核网络栈并服务多路径逐包调度。CP 当前交接不重新排列网络包。此次有重传和 OOB 不能单凭时间相关归因于线程交接，需带时间的双端证据。 |
| Shashidhara 等，*FlexTOE: Flexible TCP Offload with Fine-Grained Parallelism*，USENIX NSDI 2022 | SmartNIC 上并行处理 TCP 数据路径，并用控制面管理并发、拥塞和状态分区。 | 提醒 CPU TCP 占用最终可能成为瓶颈时，需要评估 NIC 支持和控制面能力，而非只在应用线程里增加并发。 | 依赖可编程 SmartNIC 与 TOE，R770 当前项目目标是通用 TCP 接口和普通安装默认表现。不是近期可直接移植方案，不能称为目前 TCP 经过 RDMA 数据面。 |

原文链接见文末资料。

## 结合 CPNetFlux 的设计选择
### 方向一，减少首次触页和 shmem 索引成本

当前单文件 minor fault 约为数据量除以 4 KiB，说明文件被首次写入的每个基础页都要进入内核页分配路径。不能把这 422 万次简单视作可消除的重复系统调用。此前 MADV_POPULATE_WRITE 预备与数据接收重叠，CPU 和内存争用明显，自动退出只降低其损失，预备没有成为稳定收益。分文件预建页面再复制又被第二次分配与合并吞掉。

最值得小步验证的是大 folio 的应用级可行性。分两级检查：

1. 先用小型、独立 tmpfs 映射探针确认两端 Linux 7.0 的 madvise(MADV_COLLAPSE) 对全新文件和已写入的 2 MiB 对齐区域分别返回什么，并通过 /proc/self/smaps、/proc/self/numa_maps 和 shmem 计数确认真实大 folio。检查 syscall/errno，不更改 THP 或挂载设置，不触碰正式数据。
2. 只有内核真的创建了 shmem 大 folio，才对 CP 做明确 opt-in 的 1/2/4 GiB transfer pilot。把 collapse、fault、建连、CRC、网络、发布、最终 SHA 全成本算进完整时间，同时记录缺页、页缓存锁样本、CPU、重传、rx_out_of_buffer、换出和 OOM。若只能在数据全部写完后 collapse，它可能改善后续读，却不减少网络接收中的首次页分配，应当按接收吞吐结果判定并可直接淘汰。

MADV_COLLAPSE 可能触发大块分配或同步 compaction，因此探针先于双机大文件，不改自动默认。若两端当前内核无法在原有 /dev/shm 上获得大 folio，停止用户态 THP 方向，不通过系统调参绕开。

### 方向二，调优接收局部性，兼顾 TCP 代价

线程 handoff 的效益已有强证据。每个连接由一个工作任务持有，线程仅在完整 CRC 验证的 DATA 帧边界让出。接下来先调度度量再调参数：

- 在 R2 的双节点 8/16 GiB 单文件上用 16 MiB 和 64 MiB 的节点观察间隔，与当前 4 MiB 做配对。一次只改间隔，观察吞吐、锁占比、页的 CPU 节点比例、每文件 handoff 数和 CPU 核秒。IX 的上限批处理给出“不要多余唤醒，但一定有上限”的原则。适当增加间隔可能减少任务切换。若局部性变差，应撤回。
- 同一普通下载 pilot 在 50 ms 窗口记录两端 TCP_INFO、接收队列水位、重传/乱序、线程等待时间、软中断与网卡 receive ring/rx_out_of_buffer 计数。只在诊断批次采集，普通进程墙钟不带采样。先确定 OOB 与重传是否同一轮、同一时间段上升，再选控制信号。
- 确认可归因于 CP 的接收停顿之后，再试自适应退让。参考 IX，仅在实际积压或 receiver-window/CPU 压力出现时扩大每次同一 worker 的 run-to-completion 工作量，在接收压力升高时减少非必要 handoff 或活跃 reader。不 sleep 等包、不等待凑批、不改 sysctl/ring、不随意增大 SO_RCVBUF。先做有限、显式 pilot，不能再添加凭 NUMA 大小判定的隐式规则。
- 设备统计可能反映同机其他项目或驱动队列，而非 CP。若机器背景业务出现，整对排除，不得当作负面或正面因果证据。对用户空间无法可靠读取的 NIC 计数，使用实验外采样和网卡日志，产品路径不读取或设置管理接口。

### 方向三，降低 V3 单位数据调度开销

Linux 的 GRO 已在 TCP 之下处理成批的有序 segment。应用层合并 DATA frame 只能减少 V3 帧头、校验函数和系统调用成本，无法让 TCP 内核少看线上 TCP segment。因此先用现有 16 GiB 配对数据和一个不采样的 256 KiB 基线，再测更大的 V3 帧。计入额外缓冲和小文件延迟，并检查校验失败和恢复路径。只在 CPU/帧处理成本可测下降时继续。

如果 TCP 内核/IRQ 周期仍很低，这项排在大 folio与交接停顿诊断之后。FlexTOE 和 JUGGLER 的内核/SmartNIC 机制作为平台团队的远期选择，不作为 CPNetFlux 普通部署前置。

## 下一轮执行顺序与验收

1. 先建立干净的网络和时间相关基线。对 8、16 GiB，R1→R2 原路与 handoff 交错。重复足够轮次，使用独立 SHA-256。以独立 socket-diag / TCP_INFO、/proc/net/softnet_stat 及以太网驱动计数记录窗口关联。确认每轮连接是预期的 8 条，外来流、swap 和物理错误的判据沿用既有 runner。先回答交接是否导致 OOB/retrans 的假设。
2. 小型 THP 能力探针。只测 MADV_HUGEPAGE 与 MADV_COLLAPSE 如何作用于 /dev/shm 上的 2 MiB 对齐映射，并测 syscall 本身开销及 shmem 实际大页计数。该探针不触碰项目接收内容。无大 folio时停止这条分支。
3. 优化 handoff 检查间隔。若第一步确认大页无关或低收益，则按 4、16、64 MiB 同轮对照。8 MiB 等中间值按趋势追加。单个线程每连接独占 socket，保留 8 条连接。选同时满足增益、网络计数无显著恶化且双机回归通过的最小工作粒度。
4. 独立评估帧大小。在稳定 handoff 粒度上比较支持的帧大小。一次只改帧大小。先在单节点 R770-1 做负对照，避免把双节点收益误认为协议帧收益。
5. 每个改动保留可随时关闭的单一开关，经 N 次同轮双机配对后才决定纳入默认。完整客户端下载时间必须计入建池、握手、校验和发布。性能与可靠性分两道门。至少不得恶化成功率、文件 SHA-256、恢复/断线语义、重传及 OOB。任何一项显著变差即不晋级。

本轮只形成研究方案，不实现内核策略、THP 开关、帧尺寸默认或新的自动控制。现有 d904420e0 自动 handoff 限定规则维持原样。
## 已核对的 R770 与项目证据

- 先前 R2 收 8 GiB 单文件的 cycles:pp 样本 84.74% 包含 fault/shmem 调用，31.31% 包含 shmem_add_to_page_cache 慢路径。八文件同类页缓存锁样本为 0.02%。这些分类存在调用栈重叠。
- 本轮 d904420e0 两次 16 GiB R2 接收 perf 配对中，经过 native_queued_spin_lock_slowpath → shmem_add_to_page_cache 的样本占比从 33.36%、33.54% 降至 4.18%、7.08%。Minor fault 仍约 422 万。单纯将线程放到一个 NUMA 节点不能去掉首次分配。
- 自动 handoff 采用安装版无开关选择，R2 两种单文件大小各 5 个有效配对全部提速。当前同方向 16 GiB 五对合计的接收网卡 rx_out_of_buffer 从 0 到 1,382，TCP 重传从 56 段到 1,604 段。至少一轮是同时有 714 个 OOB 的唯一回退因素，另一轮 OOB 为 668 但仍比对照快。系统层换出也曾使一对剔除。没有可靠窗口归因，不能把这些现象直接归罪于交接，也不能忽略风险。
- include/cpnetflux/core/io/receive_handoff.h 当前按 4 MiB 间隔采样执行节点、3 次连续偏离后对本 range 停止交接，8 条 lane 最多建立 24 个候选线程。
- include/cpnetflux/storage/tmpfs_receive_pipeline.h 中既有预备机制使用 MADV_POPULATE_WRITE，自动策略依据准备等待、接收窗口、积压、CPU 和乱序统计退出。原设置及 /dev/shm、内存策略均未改动。
- R770 两端都运行 Linux 7.0.0-44-generic。THP shmem 当前是 [never]，2 MiB per-size 为 [inherit]。/dev/shm 为既有普通 tmpfs，挂载项无 huge=，当前 ShmemHugePages=0、ShmemPmdMapped=0。因此大 folio是值得验证的机制，而非既成事实。
- 2 GiB 独立分区探针的全部合并成本远高于同文件写入，不复活该路径。
- V3 TCP 每个 TCP flow 保留一个 reader。修改 handoff 间隔只改变何时交接接收任务，不重新排序包或帧。
- 完整源码研究输入还包括 docs/tasks/2026-12-16-receive-hotspots.md、docs/tasks/2026-12-16-receive-buffered.md、docs/tasks/2026-12-16-receive-worker.md、docs/tasks/2026-12-16-receive-pool.md、docs/tasks/2026-12-16-receive-handoff.md。未重新遍历历史聊天。

## 主要原始来源

- Zheng, Burns, Szalay. [A Parallel Page Cache: IOPS and Caching for Multicore Systems, HotStorage 2012](https://www.usenix.org/system/files/conference/hotstorage12/hotstorage12-final39.pdf).
- Jung et al. [Pay Migration Tax to Homeland: Anchor-based Scalable Reference Counting for Multicores, FAST 2019](https://www.usenix.org/sites/default/files/fast19_full-proceedings-interior.pdf#page=78).
- Linux kernel documentation. [Transparent Hugepage Support, tmpfs/shmem](https://docs.kernel.org/admin-guide/mm/transhuge.html). Current behavior must be checked against the R770 kernel version.
- Baolin Wang. [shmem large-folio tmpfs read patch series, 2024](https://lkml.iu.edu/2410.2/00565.html). This supports the value of folio-granularity work, but the cited patch is read-side and does not establish a write-side CPNetFlux gain.
- Gao et al. [Scalable and Effective Page-table and TLB Management on NUMA Systems, USENIX ATC 2024](https://www.usenix.org/system/files/atc24-gao-bin-scalable.pdf).
- Belay et al. [The IX Operating System: Combining Low Latency, High Throughput, and Efficiency in a Protected Dataplane, TOCS 2016](https://anakli.inf.ethz.ch/papers/IX_TOCS.pdf).
- Menon and Zwaenepoel. [Optimizing TCP Receive Performance, USENIX ATC 2008](https://static.usenix.org/event/usenix08/tech/full_papers/menon/menon_html/index.html).
- Geng et al. [JUGGLER: A Practical Reordering Resilient Network Stack for Datacenters, EuroSys 2016](https://people.csail.mit.edu/alizadeh/papers/juggler-eurosys16.pdf).
- Shashidhara et al. [FlexTOE: Flexible TCP Offload with Fine-Grained Parallelism, USENIX NSDI 2022](https://www.usenix.org/system/files/nsdi22-paper-shashidhara.pdf).

## 后续交接

输入代码与数据版本固定为 dcaa6998254c9f30d689d6f4c6085a0246acb55d 和其随附 docs/experiments/2026-12-16-receive-handoff/。下一项是以小型探针验证普通 /dev/shm 映射的 THP 语义，并对 16 GiB 同轮 TCP/NIC 窗口做归因。只有这两个结果完成后，决定是否改 handoff 间隔或引入更大 folio 的显式 pilot。