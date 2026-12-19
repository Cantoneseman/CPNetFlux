# CPNetFlux 性能路线图

## 3.7 进行中，阶段 4 暂停

按用户新指令优先解决正常单文件下载的大小、资源和入口限制。以 d15c3550c 为回滚点，旧的 4.1 入口暂停。见 docs/tasks/tcp-general.md。

[阶段 3.6 条件默认](DECISIONS/tcp-adaptive-default.md)已在指定环境完成[双向正式和独立复测](experiments/tcp-adaptive/finish/README.md)。冻结 `d15c3550c`。保留三档，默认 auto。用户启动后方可进入 4.1，尚未打包或验证全新安装。以下保留历史。

[25 GB 持续接收与 TCP 读取成本](tasks/tcp-cost.md) 沿用普通 Linux TCP。优先分解接收 CPU、普通页回退和逐连接压力。先筛选同租约下一帧头合读，再决定是否扩大帧或调整调度。原生 RDMA 维持现状。

2026-12-15 当前任务为 [V3 TCP 大文件 100GbE](DECISIONS/2026-12-15-v3-tcp100.md)。对本任务取消旧的暂停扫描和 45G 前置步骤，依次核验裸 TCP、真实文件与软件改动，分别报告吞吐和无损状态。
[本轮实测与配置](tasks/2026-12-15-r770-v3-tcp100.md) 记录 8 GiB 双向整进程中位 68.58 / 83.07 Gbps。该数据依赖手工参数和私有挂载，已退出主验收。当前以安装后的 cpnetflux download、原有 /dev/shm、无显式限速和网络调优测试双向有效吞吐，先优化文件接收与调度。[普通安装实测](tasks/2026-12-15-r770-stock-tcp.md) 的单文件双向中位 21.43 / 56.94 Gbps，八文件 38.08 / 77.16 Gbps。下一步定位单文件页分配与接收拥塞。100GbE 持续无损饱和仍待验证。

[接收优化与 GridFTP 对照](tasks/2026-12-15-receive-compare.md) 固定 5e03d98c9。8 GiB 单文件 27.12 / 56.40 Gbps，8 个 1 GiB 文件 42.49 / 80.21。开关拆分支持自动下载缓存已检查的相对路径，撤回单帧同步调度。小文件有明确收益。大文件速度波动和重传仍在，

[页准备和同文件并发实测](tasks/2026-12-15-receive-pipeline.md) 固定 115cde963。整进程单文件默认 28.60 / 56.25 Gbps，预备自适应 26.25 / 38.36，五个有效配对均落后。普通下载保留直收。119 次独立逐文件校验一致，含 8 次物理丢弃和 1 次共用链路。下一步先区分首次分配、同文件争用与网络回压成本，验证能退出慢路径的调度。未达到持续无损 100 Gbps。


[接收内核热点与退出试验](tasks/2026-12-16-receive-hotspots.md) 固定 f2f32308d。普通安装单文件 27.27 / 57.74 Gbps，八文件 51.85 / 80.60。单文件主要等待集中在 tmpfs 页缓存加锁，八文件时配额记账争用突出。独立分片合并代价高。预备退出在一向有改善，相对同版直收单文件仅胜 1/8，仍保留直收。下一步比较同文件首次分配的时序和总 CPU，以直收作起点。108 次逐文件 SHA-256 全通过，1 次有物理丢弃。持续无损 100 Gbps 仍未达标。

[接收线程节点与直收基线](tasks/2026-12-16-receive-locality.md) 固定 72dc8346c。默认单文件为 24.40 / 56.55 Gbps，启动分组为 30.29 / 56.94，按同轮变化中位为 +12.6% / +0.4%。同规模候选对照有相似表现，无法归因于节点选择。首段试探在 R2 接收八文件时回退。继续默认直收，下一步区分同步启动、候选数和运行时迁移，验证全下载的准备预算。57 次逐文件校验通过，未达到持续无损 100 Gbps。

[有界接收和首次写入](tasks/2026-12-16-receive-buffered.md) 固定 7704526a3。完整配对中，8 GiB 单文件 R2 接收由 22.38 提至 34.67 Gbps，反向由 54.61 降至 50.87 Gbps。默认仍为直收。下一步控制线程生命周期和数据复制两个变量，验证写入执行节点集中程度和吞吐的关系。

[独立线程直收与执行节点](tasks/2026-12-16-receive-worker.md) 固定 eeec19609。R2 收 8 GiB 单文件 7 对中位从 23.72 到 30.61 Gbps，复测批次有回退。R1 收八文件 4 对全部退步。保留默认直收，继续对比复用线程和逐范围新建线程，观察跨通道同步窗口。

[复用接收线程和共享时钟](tasks/2026-12-16-receive-pool.md) 固定 a9b131ee6。八文件 128 个范围复用 8 个线程。R1 接收八文件 76.91 Gbps，原直收 77.18。R2 接收方向批次波动明显。50 ms 节点分布没有改善下一段速率预测，继续保留默认直收。

[安装版按接收拓扑交接](tasks/2026-12-16-receive-handoff.md) 固定 d904420e0。R2 收 8、16 GiB 单文件由 25.52、24.38 提至 42.36、42.50 Gbps，十对全胜。R1 及多文件维持直收。优先追查 16 GiB 重传和缺缓冲，仍未达到无损 100 Gbps。

[接收端文献机制与设计顺序](tasks/2026-12-16-receive-design-literature.md) 固定输入 dcaa6998254c9f30d689d6f4c6085a0246acb55d。下一步先做不改系统配置的小型 shmem 大 folio 探针，并对 R2 大文件 handoff 的 TCP/NIC 反压计数建立时间窗口归因。无 folio收益时停止该方向，再显式对照 4/16/64 MiB handoff 间隔。后续 V3 帧大小只做独立实验。当前自动 handoff 范围不扩展，可靠性与吞吐分别验收。

最新验收：已形成[受控上机候选](release/R770_FIELD_TRIAL_CANDIDATE.md)及[上机说明](release/R770_FIELD_TRIAL_RUNBOOK.md)。阶段80五对1GiB CP30.80/GridFTP12.10Gbps；阶段85完整234任务/1807.62秒及六项跨机故障分别通过；[阶段86](tasks/2026-11-13-field-trial-tls-closeout-86-result.md)已补齐真实重启前后TLS/完整树验证，复合验收通过。运行程序不变，历史FAIL保留；RX/TX已恢复1024/1024，凭据与payload清理。仅限定内存TCP候选，不代表持续31G、磁盘持久化、加密吞吐或100G/生产ready。下一步进行新现场准入，不启动新的性能扫描。

历史实测：[阶段75](tasks/2026-11-12-field-trial-comparison-75-result.md)1GiB五对中位CP31.075/Grid12.352Gbps；[阶段77](tasks/2026-11-13-field-trial-continuation-77-result.md)dense各3次0.399/0.945秒、tiny各3次3.504/2.561秒，mixed文件全对但空目录丢失。上述为旧运行时成绩，不能搬到新二进制。临时RX4096已恢复1024，阶段77现场已清理；新窗口需重新准入，不启动吞吐参数扫描。

历史开发补项：[阶段68：工作租约迁移恢复修复](tasks/2026-11-12-whole-file-retry-68-result.md)。双端各156/156相关回归通过，原512B故障场景6/6复核；[阶段67：默认关闭端口计划](tasks/2026-11-12-tcp-source-plan-67-result.md)完成一次1MiB实际四队列映射。该阶段未新增性能成绩；其后1GiB验收已由阶段69执行并失败，下一步以页首为准。当前验收结论以页首为准。

历史诊断：[阶段66：RX队列聚集隔离对照](tasks/2026-11-12-rss-queue-control-66-result.md)。同速四流分散队列时OOB/missed为0；集中单队列触发各+310并停止。没有新增CP性能成绩，下一步验证软件TCP连接布局及恢复/端口复用；正式比较仍NO-GO、稳定性未开始、上机NOT_READY。

前序观测交付：[阶段65：连接/接收队列观测补全](tasks/2026-11-12-rss-flow-evidence-65-result.md)。12条低速probe的RSS预测全部验证；V3实际端口及最后CPU/NAPI已实现，双端各5项回归、一次0字节跨机功能核验通过。没有新增吞吐成绩，OOB因果尚未关闭；比较、稳定性和上机状态仍以下列阶段64失败边界为准。

当前交付复核：[阶段64正式比较中止](tasks/2026-11-12-field-trial-comparison-64-result.md)：固定版本仅1/5完整有效配对，第2对CP在R1触发OOB/missed各+1275；比较NO-GO、稳定性未开始、上机NOT_READY。代码与既有工程闭环保持，不发布速度倍数或稳定40G。

开发闭环已验收：[阶段60结果](tasks/2026-11-12-field-trial-closeout-60-result.md)。双端相关278项通过；后续比较/稳定性状态以阶段64为准。

前次入口验收：[阶段63结果](tasks/2026-11-12-field-trial-sender-policy-63-result.md)：既有应用pacer的私有后端入口已完成，双端相关7/7；唯一1GiB完整目标任务39.924Gbps，内容/资源/页型/网络/清理通过。仅单次可行性，旧40G/M2门未过；其后正式GridFTP比较在阶段64失败，长时稳定性仍未开始。原kernel ceiling样本OOB/missed +1344的失败保留，不作收益对照。

当前用户优先级：[保持性能、已有阶段闭环→GridFTP复测→稳定性→上机候选](tasks/2026-11-12-field-trial-closeout-60.md)，见[路线决定](DECISIONS/2026-11-12-field-trial-freeze.md)。旧M2结果保持；暂停自动推进内存后端/40Gbps调优，仅补清理缺陷与交付。

历史Task58交付C：[Task58后最终集成与边界](tasks/2026-11-12-performance-delivery-c-task58.md)、[当前冻结清单](tasks/2026-11-12-performance-delivery-c-task58-freeze.json)：代码/配置/回归/现场与备份收口；ENGINEERING CLOSED / M2 OPEN，正式资源门仍未通过。

最新交付：[Task58 / 有界8GiB与正式M2资源停止](tasks/2026-11-12-v3-private-m2-58-result.md)：固定双profile/五对矩阵和8GiB能力已实现；唯一尝试在第1个control源write时因R2 host pswpout +1页停止，未启动网络传输，完整样本0。源leaf swap/回收为0、user-1002祖先swap +4096B，具体对象未识别。已补MemFree≥9.25GiB的分配前拒绝；最终双端相关8/8通过，原输入双端262/262及候选恢复各2/2通过。M2 OPEN，当前资源未准入，不重跑；[冻结](tasks/2026-11-12-v3-private-m2-58-freeze.json)。

前次交付：[Task57 / 原生必要准备与交付C冻结](tasks/2026-11-12-v3-private-setup-57-result.md)：五对准备门通过（旧中位53.40ms→native 7.62ms），最终两端相关CTest各261/261、kernel pacing smoke各连续10次通过；唯一1GiB完整目标任务**40.865Gbps**，必要准备计入，内容/资源/网络/页型/清理均通过。仅单次可行性准入，正式8GiB M2与稳定性仍开放；[冻结清单](tasks/2026-11-12-v3-private-setup-57-freeze.json)。默认关闭，不追加本轮样本或参数扫描。

旧M2后续（按阶段60决定暂缓）：8GiB源/目标分配压力与后端设计不自动重启；正式40Gbps/CV/配对及zero host swap门保留。当前先完成固定版本比较和稳定性，8GiB不准入时明确NOT_RUN。

历史交付：[Task56 / 内核TCP pacing与交付C冻结](tasks/2026-11-12-v3-kernel-tcp-pacing-56-result.md)：默认关闭机制已实现，R2相关259项通过、R1失败修复后定向5项通过，两端候选恢复各2项通过。唯一1GiB完整目标任务35.388Gbps，网络/资源/内容/页型/清理通过，但未达40Gbps准入。四lane ceiling回读不等于实际整形；一次0错误不关闭OOB因果。停止追加本候选和8GiB矩阵，M2仍开放；[冻结清单](tasks/2026-11-12-v3-kernel-tcp-pacing-56-freeze.json)。

历史交付：[Task55 / 私有tmpfs完整V3准入与交付C冻结](tasks/2026-11-12-v3-private-tmpfs-55-result.md)：默认关闭的有界后端与两端各18项相关回归通过。唯一1GiB样本计入必要目标准备后35.710Gbps，OOB/missed各+261，网络门失败；原始客户端窗口45.922Gbps不计为合格性能成绩。资源/内容/实际页型/清理通过，未运行新8GiB矩阵，M2仍开放；停止本候选的追加payload与扫描。冻结见[清单](tasks/2026-11-12-v3-private-tmpfs-55-freeze.json)。

前序机制：[首次大页54](tasks/2026-11-12-v3-private-tmpfs-54-result.md)仅局部五对通过；
[ID水位53](tasks/2026-11-12-v3-record-id-watermark-53-result.md)已交付。当前下一步以阶段64结果与路线图页首为准，不沿用旧文档“待做1GiB”的历史下一步。

交付C历史快照已核对Task51/52版本：[冻结清单](tasks/2026-11-12-performance-delivery-c-freeze.json)、[交付结果与边界](tasks/2026-11-12-performance-delivery-c.md)。工程交付完成，M2/网络稳定性开放；历史Task50冻结保留原版本，不作为新代码性能成绩。

更新：2026-11-12。当前决定：[按性能里程碑推进](DECISIONS/2026-11-10-v3-performance-milestones.md)。
最近交付：[发送节奏50与本阶段收尾结果](tasks/2026-11-11-v3-sender-pacing-50-result.md)：ENGINEERING CLOSED / M2 OPEN；已验收大文件成绩见[M1-44](tasks/2026-11-11-v3-large-file-m1-44-result.md)。
历史结果保留原提交、负载与结论；本页规定下一步，不产生新的性能成绩。

本阶段已按[收尾与串行交接](tasks/2026-11-11-performance-stage-closeout-handoff.md)结束：
发送候选实现与回归通过，唯一1GiB可行性任务28.221Gbps，未达40Gbps正式矩阵准入；未运行新8GiB矩阵。
工程交付、冻结配置与边界评估完成，M2和长期稳定性仍开放；停止追加同类诊断或参数扫描。
2026-11-12已交付[B的离线成绩复核与NO-GO判定](tasks/2026-11-11-v3-sender-pacing-50-result.md)：A未达速率准入，新正式M2为0样本；历史M1原始hash与十个完整任务复算通过，未将未测项计为pass。
2026-11-12交付C已完成：[最终冻结清单](tasks/2026-11-11-v3-sender-pacing-50-freeze.json)固定默认/实验/诊断配置、代码与二进制；回归证据及两端现场清理复核完成，阶段工程报告项收口，M2/稳定性未达标。
用户新提出的[统一工作单元/预算采样/策略记忆](ideas/2026-11-11-unified-work-unit-and-budgeted-policy-memory.md)已存档为DEFERRED，本轮不开发；阶段结束后也需用户明确重启。

## 新目标执行（2026-11-12）

用户已要求在上一阶段收尾后继续修复实验暴露的问题并推进开发。[等待成本51](tasks/2026-11-12-v3-pacing-wait-51.md)先做一次无payload定向定位，确认机制后只改一个有界任务局部候选；不重开参数扫描、不放宽M2/资源门。下文Task50/C的结束状态是上一阶段历史交付，不表示停止本次新目标。原生RDMA及DEFERRED新idea仍暂停。

任务51结果：[有界timerfd等待修复](tasks/2026-11-12-v3-pacing-wait-51-result.md)已完成并固定52acbeb9；
两端相关CTest各241通过，唯一1GiB可行性36.478Gbps，完整性/资源/网络/清理通过。
未达40Gbps准入，新8GiB正式样本0，不能与Task50或历史M1算跨提交收益。
本候选停止追加rate/lane/wait扫描；下一设计检查接收端页管理/搬运中是否还有具体可减工作，
与已有聚合写及失败population/direct-receive/collapse路径区分；原生RDMA及DEFERRED工作仍暂停。

Task52已完成[默认关闭exact-read实现与结果](tasks/2026-11-12-v3-tcp-exact-read-52-result.md)：
两端相关254/254通过；唯一1GiB的4096个大负载均一次recv完成。
新driver的channel/lane索引错误已用实际合同测试修复；原始记录不改、只离线复核。
窄窗OOB +52、刷新尾窗missed +52，网络门FAIL；36.011Gbps仅原始耗时，不是合格性能成绩。
未达40且网络门失败，不追加8GiB或扫描，exact-read保持默认off，M2/网络稳定性OPEN。
下一实现前须在TCP接收/CRC/新目标页管理的数据所有权与搬运中识别具体可减工作，
区别于已关闭候选；不增加通用profiler轮次。原生RDMA及DEFERRED工作继续暂停。

Task55已完成默认关闭私有tmpfs实验后端与本轮交付C冻结，见[结果](tasks/2026-11-12-v3-private-tmpfs-55-result.md)。
新目标大页实际生效，但唯一1GiB完整目标任务35.710Gbps、OOB/missed各+261；
资源/内容/清理通过，网络门FAIL。没有新的合格吞吐成绩或8GiB M2样本。
本候选停止追加试验；下一机制必须解释可减少的接收服务工作与OOB证据边界，
不放宽门、不扫描参数，也不自动重启RDMA/DEFERRED项。

Task56已完成[实现、完整任务与交付C冻结](tasks/2026-11-12-v3-kernel-tcp-pacing-56-result.md)。
per-socket内核TCP pacing四lane回读通过，无应用逐帧timer；唯一1GiB完整目标35.388Gbps，
观察窗OOB/missed为0，但没有稳定性/因果证据，未达40Gbps。本候选停止追加payload与扫描。
该历史下一步已由Task57执行：实际必要准备工作被减少，单次完整任务40.865Gbps准入；
不能跨提交算收益，也不能将该样本等同正式M2。后续以页首Task57结果为准。

## 当前主线

**M1已在8GiB完整V3 TCP任务中跨过30Gbps；Task57完成必要准备优化与单次1GiB完整目标40.865Gbps准入。正式40–50Gbps M2仍未验收，默认配置没有晋级。** Task58唯一正式尝试在源准备host swap门停止，未传输；有界8GiB能力与物理free保护已交付，资源条件仍未通过。
完整V3 TCP 256KiB DATA与有界接收buffer已完成1GiB同提交对照，见[Milestone35结果](tasks/2026-11-10-v3-large-file-milestone-35-result.md)。[定向网络归因36](tasks/2026-11-10-v3-receive-network-36-result.md)和[诊断40](tasks/2026-11-11-v3-rx-queue-irq-correlation-40-result.md)的固定路径采样均未复现缺缓冲事件；[1MiB DATA候选37](tasks/2026-11-10-v3-data-frame-1m-37-result.md)和[queued mmap接收候选38](tasks/2026-11-10-v3-receiver-pipeline-38-result.md)均NO-GO。Diagnostic39在R770-2一次8GiB源准备中验证全页驻留、零pswpout、零进程/叶cgroup swap。M1-41驱动已实现，但唯一矩阵在首个control任务的资源门中止，没有完整传输样本；详见[M1-41结果](tasks/2026-11-11-v3-large-file-m1-41-result.md)。新一轮[M1-44](tasks/2026-11-11-v3-large-file-m1-44-result.md)完成五对8GiB交错对照，组合配置中位34.159Gbps，通过正式M1门。
诊断40的固定256KiB DATA/1MiB接收buffer采样未复现RX缺缓冲事件；M1-41也未形成可比较吞吐，不能据此推断网络或候选收益。[任务42](tasks/2026-11-11-v3-resource-gate-failure-evidence-42-result.md)已补全失败swap状态与客户端receipt；[任务43结果](tasks/2026-11-11-v3-host-pswpout-attribution-43-result.md)在两端120秒空载观察中未复现host变化，M1-41单页事件仍未归因。[M1-44结果](tasks/2026-11-11-v3-large-file-m1-44-result.md)在10个完整任务中均满足资源、内容、接口计数与清理门；两端host pswpout增量为0。当前只报告受限TCP/tmpfs实验成绩。Entry锁内CRC combine不再开发：实测成本约为采样接收CPU的0.013%。不得增加接收线程、队列深度或网卡系统调优。
M1-45 profile诊断记录6/10个frame矩阵样本完整，最后一个宽窗口 rx_missed_errors +405；后续审查确认旧窗口跨传输和本地校验，无法归因。Task46首个off样本的窄窗口观测到 rx_out_of_buffer +237后按停止门中止，profile对照无结论。Task47复算发现rx13/rx16 page-pool empty/slow +8/+10，不能归因接口OOB；Task48核对精确mlx5源码，确认rx_out_of_buffer由shared-device Q counter聚合且没有RX队列ID，现有debugfs/tracepoint也未提供逐RQ归属，详见[Task48结果](tasks/2026-11-11-v3-rx-oob-driver-source-audit-48-result.md)。新GridFTP加密诊断也在1GiB明文样本记录R2 missed/OOB +104，4GiB组因host swap中止，不能归为CPNetFlux mmap独有问题。[Task49结果](tasks/2026-11-11-v3-rx-lane-diagnostic-49-result.md)：driver窗口/停止门已修复；首个1GiB单路pwrite、无详细profiler样本记录R1 OOB/missed各+171，四路按门未运行，完整性/资源/清理通过，无有效性能结果。说明降到一路仍未避免现象，不提供流/RQ因果。[Task50结果](tasks/2026-11-11-v3-sender-pacing-50-result.md)：显式每lane12Gbps应用DATA准入pacer实际生效；唯一1GiB四路样本28.221Gbps，内容、资源及三个网络观察窗口通过，但速率未达40Gbps准入，未运行新8GiB正式矩阵。它不是同提交收益对照，不能与历史M1直接计算退化；一次零事件也不能关闭OOB因果。候选默认off、不推荐用于性能配置，本阶段停止实验；M2及稳定性仍开放。
R770-1单人串行、同一时刻一个写入者；R770-2只接收固定提交。

## 已验证成果与当前性能边界

| 类别 | 已有事实 | 仍未完成 |
|---|---|---|
| 三阶段/可靠性工程 | V3三阶段工程收口；[Publication31](tasks/2026-11-10-v3-publication-reconcile-31-result.md)修复可证明自有hard-link发布后的CRC32C恢复窗口 | 不是所有发布方式/掉电恢复保证，不代表性能达标 |
| 大文件 | [Milestone35](tasks/2026-11-10-v3-large-file-milestone-35-result.md)1GiB候选数据；[M1-44](tasks/2026-11-11-v3-large-file-m1-44-result.md)同提交8GiB：default 28.126、combined 34.159Gbps，两组中位速率之比提升21.45%，5/5改善 | 40–50、70–85、100Gbps仍未验收；M1组合效应未在8GiB拆成单项归因，不能跨负载/提交累加收益 |
| 小文件 | [S1摘要缓存22](tasks/2026-11-09-v3-summary-path-22-result.md)三组受测任务T_ready下降44.7%/54.5%/41.5%，显式cached可复现 | 默认original；S1B默认晋级仍受环境门阻塞；不是payload加速或自适应微批 |
| 单次准入 | [Task57](tasks/2026-11-12-v3-private-setup-57-result.md)1GiB完整目标40.865Gbps，必要准备计时、全部准入门通过 | 没有A/B、CV或正式8GiB M2；不证明稳定40Gbps、磁盘/TLS/RDMA性能 |
| 机制资产 | [TCP所有权32](tasks/2026-11-10-v3-tcp-buffer-ownership-32-result.md)诊断发送CPU下降19.84%，完成通知/有界池通过对应测试 | 墙钟无可信改善，不集成默认；可作未来有新依据的组合资产 |

大文件参考条件：R770-2→R770-1、单个8GiB驻留tmpfs源/全新tmpfs目标、4路TCP、
queued发送/inline实验mmap接收、CRC32C/verified_chunks、checkpoint16、TLS/压缩off、
commit_sync=none。这是受限实验配置，不是默认、磁盘持久化、原生RDMA或生产成绩。
scope16/17及其他负载/计时合同不能跨轮直接算收益；最新提交需重新固定对照。

## 当前待办及依赖

| 顺序/状态 | 工作 | 交付与进入条件 |
|---|---|---|
| DONE EXPLICIT | 完整V3大负载DATA原型 | 256KiB逻辑DATA+4B CRC，能力/控制限额/预算/恢复通过；保持65532B默认 |
| DONE 1GiB | 同提交完整任务A/B | 两机制分别五对交错完整任务，全SHA/checkpoint通过；1GiB结果不能替代8GiB M1 |
| DONE EXPLICIT | 一个下一核心机制 | 按ss背压证据实现1MiB请求的接收buffer，实际2MiB/socket、4 lanes上限；显式、默认off |
| DONE / NO-GO | 1MiB DATA帧扩展 | [37结果](tasks/2026-11-10-v3-data-frame-1m-37-result.md)：五对1GiB吞吐未改善，候选CV 9.21%，与接收接口miss计数增加相伴；运行时选项已撤回，不再做帧大小扫描 |
| DONE / NO-GO | queued mmap接收交接 | [38结果](tasks/2026-11-10-v3-receiver-pipeline-38-result.md)：固定depth2队列，五对1GiB全退化，吞吐-13.65%、采样接收CPU+47%；候选已撤回，不再扫描队列深度或唤醒策略 |
| DONE / NO-GO | Entry锁内CRC combine | [Diagnostic39](tasks/2026-11-10-v3-source-residency-ownership-39-result.md)：256KiB combine约0.1084ms/GiB，相对约0.85 receiver CPU秒/GiB仅约0.013%；不改运行时 |
| SOURCE PREP PASS | 8GiB源驻留与换出 | [Recheck34](tasks/2026-11-10-v3-summary-default-recheck-34-result.md)的失败 count gap由[Diagnostic39](tasks/2026-11-10-v3-source-residency-ownership-39-result.md)补齐一次：同进程/cgroup下全页驻留、pswpout及swap为0；仅为源准备诊断 |
| ATTEMPT ABORTED / NO PERFORMANCE DATA | 8GiB旧M1尝试 | [M1-41](tasks/2026-11-11-v3-large-file-m1-41-result.md)：首个control任务在host swap资源门中止，零完整样本；不重跑。失败证据见[任务42](tasks/2026-11-11-v3-resource-gate-failure-evidence-42-result.md)，空载归因见[任务43](tasks/2026-11-11-v3-host-pswpout-attribution-43-result.md) |
| PASS | 8GiB正式M1验收 | [M1-44结果](tasks/2026-11-11-v3-large-file-m1-44-result.md)：34.159Gbps combined中位、CV 3.24%、5/5配对改善；DATA帧中位139,264→32,768，接收端CPU采样下界7.99→6.77s。40–50Gbps目标仍开放 |
| ABORTED / NO PERFORMANCE RESULT | M1-45接收端profile诊断 | [结果](tasks/2026-11-11-v3-receiver-profile-diagnostic-45-result.md)：frame矩阵在6/10样本后因宽窗口 `rx_missed_errors` +405停止；receive-buffer矩阵未运行。只读审查确认旧窗口跨传输及本地校验，不能归因 |
| ABORTED / NO PROFILE OR PERFORMANCE RESULT | Task46 profile扰动与窄计数窗口 | [结果](tasks/2026-11-11-v3-profile-overhead-counter-correlation-46-result.md)：profile-off首个1GiB样本观察窗口记录 rx_out_of_buffer +237后停止；完整性/资源/清理通过。Task48源码核验确认该计数无逐RQ归属；按Task48合同仅进行1GiB 1-lane/4-lane无profiler复现，不重跑profile矩阵 |
| DONE / DIAGNOSTIC ONLY | Task47 page-pool队列计数复算 | [合同](tasks/2026-11-11-v3-rx-page-pool-counter-analysis-47.md)与[结果](tasks/2026-11-11-v3-rx-page-pool-counter-analysis-47-result.md)：分析器输出RX packet/page-pool/WQE/buffer错误delta；Task46快照复算为rx13/rx16 empty/slow +8/+10，buff_alloc_err/wqe_err为0。Task48精确源码确认R1的rx_out_of_buffer没有逐队列归属；下一步限于有资源门的1GiB lane-count复现，无性能结论 |
| DONE / SOURCE AUDIT ONLY | Task48 精确mlx5源码核验 | [计划](tasks/2026-11-11-v3-rx-oob-driver-source-audit-48.md)与[结果](tasks/2026-11-11-v3-rx-oob-driver-source-audit-48-result.md)：精确Ubuntu tag确认rx_out_of_buffer是聚合qcnt字段，没有RQ归属；现有只读接口未找到逐RQ OOB；下一步为有界1GiB 1-lane/4-lane复现 |
| DONE / ABORTED FIRST SAMPLE | Task49 lane诊断与停止门 | [结果](tasks/2026-11-11-v3-rx-lane-diagnostic-49-result.md)：1-lane pwrite首样本OOB/missed +171，4-lane未运行；SHA/资源/清理通过，无性能结果；停止门工程交付完成 |
| DONE / DIAGNOSTIC ONLY | Task50有界发送准入 | [结果](tasks/2026-11-11-v3-sender-pacing-50-result.md)：四lane共4096帧实际受控，机制/正确性通过；唯一1GiB为28.221Gbps，低于40Gbps准入，未运行新8GiB矩阵；默认off，不推荐性能配置 |
| DONE / NOT ADMITTED | Task51 timerfd等待修复 | [结果](tasks/2026-11-12-v3-pacing-wait-51-result.md)：相关回归两端各241；唯一1GiB36.478Gbps、网络门通过，但未达40准入、无收益对照 |
| DONE / FORMAL RESOURCE STOP | Task58 有界8GiB正式M2 | [结果](tasks/2026-11-12-v3-private-m2-58-result.md)：第1个control源准备host swap +1页停止，0完整/0网络任务；源leaf swap/回收0，祖先swap +4096B。已补分配前物理free保护，当前不准入；不原样重跑 |
| DONE / FEASIBILITY ADMITTED | Task57 必要目标准备 | [结果](tasks/2026-11-12-v3-private-setup-57-result.md)：有界native supervisor、日志完整性修复、两端各261项及各10次smoke通过；五对准备节省中位44.38ms，唯一1GiB完整目标40.865Gbps、全门通过。只准入后续新合同，正式M2未运行 |
| DONE / NOT ADMITTED | Task56 内核TCP pacing | [结果](tasks/2026-11-12-v3-kernel-tcp-pacing-56-result.md)：四lane socket配置通过，唯一1GiB完整目标35.388Gbps，工程/资源/网络门通过；速率不足，不追加样本，默认off |
| DONE / NETWORK STOP | Task52 TCP exact-read | [结果](tasks/2026-11-12-v3-tcp-exact-read-52-result.md)：两端254项通过，4096大负载/4096recv；原始36.011Gbps因OOB/missed各+52不作合格成绩，默认off、未运行新矩阵 |
| ENGINEERING CLOSED / M2 OPEN | 本阶段集成与边界收尾 | [Task50收尾](tasks/2026-11-11-v3-sender-pacing-50-result.md)：两端相关CTest各126/126，开启候选额外4/4；冻结配置、资源/清理和版本证据完成。原生RDMA仅评估MR预算/所有权重启条件，继续暂停；不自动追加诊断或启动DEFERRED idea |
| DONE / NOT REPRODUCED | host `pswpout`归因诊断 | [任务43结果](tasks/2026-11-11-v3-host-pswpout-attribution-43-result.md)：两端120秒无payload观察均稳定，未定位M1-41单页增量；M1-44已通过独立host swap-out门，但这不改变M1-41旧结果；不重跑M1-41 |
| DEFERRED | S1B摘要缓存默认晋级 | 保留显式收益；等待对应环境/大文件回归门，不抢占大文件主线 |
| DEFERRED | 小文件固定/自适应成员微批 | 独立完成时间目标；利用S0/S1及S2证据，后续设计成员恢复/事务，不包装已有pending-window为新微批 |
| DEFERRED / DESIGN ONLY | 统一工作单元与预算感知策略记忆 | [设计备忘](ideas/2026-11-11-unified-work-unit-and-budgeted-policy-memory.md)：大文件range/小文件聚合统一抽象，粒度选择与BACS-M思路扩展；当前仅存档，不实现、不替代M2 |
| DIAGNOSTIC DONE / CAUSE OPEN | 网络稳定性与原生RDMA | 诊断40当前固定路径一次未复现；37历史候选总 `rx_missed_errors` +2,169、256KiB对照+36仍无队列/流级归因。任务43的host swap事件观察未复现且不能解释M1-41单页变化；M1-44的10个TCP样本均无rx_missed_errors增量；旧网络因果仍开放，原生RDMA运行时优化继续暂停 |

### 已结束候选的处置

- sender-inline、population、direct-receive、seed+collapse、source-mmap当前具体候选不原样重跑。
- Task52 exact-read机制成立但网络停止门触发、无吞吐收益证据，保持默认off；不重复小负载或参数扫描。
- Task50应用发送pacer机制成立，速率准入未达；保留默认off诊断，不扫描sleep/rate/lane参数或追加小负载。
- [S2C序列化26](tasks/2026-11-09-v3-tree-serialization-runtime-26-result.md)完整任务慢2.50%，保留original默认。
  “保存更快→全量快照更多”的证据用于未来保存机制设计；不删必要checkpoint/ACK。
- TCP零拷贝32保留独立诊断及CPU效率证据，不自动集成、不重复调参求通过。
- 256KiB逻辑DATA路径保留；1MiB DATA尺寸扩展、queued mmap接收和当前Entry锁内CRC combine候选均NO-GO。CRC算法与校验语义不变；诊断40未复现RX错误，不再重复同类采样；M1-41仍不重跑；M1-44两端资源门通过，旧单页事件不因此视为已归因。
- scope33“不再自动追加通用profiler”的止损原则保留；其“先证明≥10%才可开发”的前置限制失效。
- 不修改这些历史任务的实验数值与原判定；旧“下一项”按本页和里程碑35执行。

## 分层验收与效率规则

| 层级 | 通过条件 |
|---|---|
| 原型准入 | 具体机制、有成本证据、限定接口/预算与对照。无需提前证明10%或局部15%收益 |
| 正确性/机制 | CRC、租约、恢复、发布、边界/故障及资源通过，目标工作量确实变化；小样本只说明该负载 |
| 优化保留 | 同配置收益超过测量噪声，综合吞吐、CPU/GiB、内存、复杂度与回退；不设所有候选统一10%门 |
| 正式M1 | 同提交8GiB完整任务至少五对交错对照，候选task_rate中位≥30Gbps且有可信配对改善；CV≤5%、至少4/5配对改善，内容/资源/恢复通过 |
| 后续M2/稳定性 | 验证40–50Gbps及扩展机制；网络异常、方向/TLS/磁盘/持久化/长时分别验收，不用M1替代生产readiness |

每个机制默认一轮原型、一轮有原因的修正；噪声不清报告不确定，不挑样本或无界重复。
简单稳定3%–5%可有保留价值，CPU收益可独立记录；都不能自动宣称吞吐达标或默认晋级。
新观测先说明要区分的解释与下一行动，最多一轮定向采集。复用驱动/测试/清理，不为每次检查建立新阶段。
每轮按完整任务成绩、可用能力、关键障碍和下一交付汇报，提交数/测试数仅作为证据。

## 配置、资源与实验纪律

- 默认行为：sender/receiver queued、pwrite、read0/write0、depth2/batch1；保留默认full校验。
- 大文件参考：4 connections/活跃range，queued sender、inline实验mmap receiver；
  64MiB/lane映射、总256MiB、总payload预算64MiB。新大帧必须按全部持有者重算，不增加总预算。
- sender pacing默认off；1500000000仅为plain TCP、1..4 lanes显式诊断，不向TLS/RDMA/压缩外推。
- 小文件summary默认original、cached仅显式；tree serializer默认original；详细profile默认off。
  新鲜下载auto pending-window实际仍为2，历史窗口收益不外推。
- 源/输出各≤8GiB、MemAvailable≥12GiB、owned swap及host swap-out增量为0，正式源驻留；
  原资源门保持。≤1GiB任务也必须满足门；8GiB阻塞时不能以换计数基线或预热排除成本过门。
- 同提交、同配置构建/版本/二进制SHA核对后才能互传；数据显式bind192.168.100.2/.1并记录路由/计数。
- 每个成功任务保留CRC、V3工作租约、checkpoint/恢复/原子发布及外部SHA；失败吞吐不得用planned bytes。
- 仅R770-1写源码/Git，R770-2接收固定提交；不改共享网络、THP、swap或服务；不使用子代理/worktree。

详细复现配置见[三阶段指南](V3_TRANSFER_STAGES.md)、scope17/35；服务器和构建见[环境](coordination/ENVIRONMENT.md)。
历史研究/生产边界见[研究基线](RESEARCH_BASELINE.md)，结果索引见[文档导航](README.md)。
