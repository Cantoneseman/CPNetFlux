# CPNetFlux 16 GiB 接收流水线、回退和尾段调度

**R2 将下一块 2 MiB 大页的准备与当前块的读取和 CRC32C 校验重叠，独立复测整文件中位数从 65.35 提高到 80.04 Gbps，增加 22.48%。筛选和复测共 8 对均提速，CPU 成本也在 8 对中全部上升。复测重传与物理丢弃增加，保留为默认关闭的实验选项。R1 没有稳定增益，保留前一轮候选。**

共 59 次完整双机传输，含 12 次机制计时、7 次深入诊断、双向 32 次筛选、8 次单方向复测，总有效载荷 944 GiB。472 条数据连接，全部通过 CRC32C 和独立目标 SHA-256 复读比对。每个样本源和目标均为 `c31170af63959396ec946fbb94881d428df8ed1ebcf15ef83dc27359daf1adac`。两端无换入换出、OOM kill、网卡物理 CRC 错误和发送错误增量。接收进程重缺页、接收端 softnet drop 为零。接收端物理丢弃合计 22495，样本全部保留。

## R2 独立确认

在筛选首对后、四轮筛选结束前，按诊断中的准备等待证据选定单独提前一块，用独立种子 613 复测。四对各自按同一构建、同一环境比较，未开启读取反馈，未改变发送分派。该批次没有与筛选混合计算中位数。

|轮次|顺序|上轮候选 Gbps|并行 Gbps|配对差 Gbps|CPU 秒/GiB 差|OOB 对照 → 并行|物理丢弃对照 → 并行|
|---|---|---:|---:|---:|---:|---:|---:|
|1|AB|66.48|80.47|+13.99|+0.192|519 → 2489|0 → 4118|
|2|BA|64.19|79.60|+15.41|+0.175|6289 → 4228|56 → 1095|
|3|BA|66.39|84.48|+18.09|+0.125|221 → 5036|0 → 1101|
|4|AB|64.31|73.38|+9.07|+0.321|5056 → 951|0 → 6988|

- 速度方面，配对差中位数 +14.70 Gbps。整文件中位用时 2.104 → 1.717 秒。样本标准差 1.26 → 4.59 Gbps。复测四次均超过 70，筛选四次中有两次低于 70。两批都快于同期对照，但绝对速度仍有波动。84.48 为一次整文件结果，不能当成稳定速度。
- 资源方面，接收 CPU 0.963 → 1.151 秒/GiB，增加 19.47%。轻缺页中位数 23539 → 23520，几乎不变。发送窗口受限占比中位数 80.45% → 57.79%。诊断组观察到接收线程获取可写区的等待大幅减少，同时执行准备和消费的代价增加。
- 网络方面，四次合计 OOB 12085 → 12704，增加 5.12%。物理丢弃 56 → 13302，重传字节 17576128 → 38858192，占比 0.025577% → 0.056546%。第二对均为两对共享、四条单独的末次 ID 分布，用时缩短，OOB 与重传减少，但物理丢弃仍多 1039。第四次并行的八条连接各有一个不同末次 ID，八条均重传，合计 12059464 字节。单看 OOB 会漏掉这种退化。两组非共享连接的重传总字节为 1465504 → 21463004。共享分布、应用并发度与流量强度仍需分离，此处不认定丢弃的根因。
- 独立目标 SHA-256 用时中位数 11.636 → 11.645 秒。连同复核总秒数为 13.774 → 13.361，含复核吞吐 9.978 → 10.286 Gbps。各列独立取中位数，分项不保证相加后等于总量列。

## 关闭诊断的双向筛选

与上轮候选在同一构建、同一批次对照。这一批的原候选中位数为 R1 79.67 和 R2 60.16 Gbps。[上轮独立复测](../receive-dispatch/README.md)为 80.40 和 65.41。R2 对照本身随批次变化约 5 Gbps，跨批次数字不用于计算本轮提升。

|接收端|方案|整文件中位数 Gbps|范围|比对照|较快对数|CPU 秒/GiB|窗口受限 %|重传字节 %|OOB 合计|
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
|R1|原候选|79.67|77.39～81.58|基准|—|0.655|32.27|0.078093|37003|
|R1|预测调度|80.03|75.80～81.33|+0.45%|2/4|0.661|35.55|0.081998|38988|
|R1|读取反馈|80.28|78.41～81.30|+0.77%|2/4|0.665|34.20|0.103803|49362|
|R1|预测和反馈|79.21|78.60～81.10|−0.58%|2/4|0.711|39.62|0.083018|39432|
|R2|原候选|60.16|58.16～62.17|基准|—|1.050|90.31|0.042267|20050|
|R2|读取反馈|59.33|58.88～60.23|−1.38%|2/4|1.071|94.69|0.006421|3045|
|R2|大页准备并行|71.43|67.63～75.80|+18.73%|4/4|1.326|93.83|0.007982|3781|
|R2|并行和反馈|71.60|69.55～74.09|+19.00%|4/4|1.336|89.87|0.006818|3222|

R1 三种方案均只赢两对。按两因素交叉对比，预测调度和读取反馈的吞吐主效应中位数分别为 −0.60、+0.81 Gbps。反馈对应的 OOB 主效应四轮均为正。在原调度上增加反馈，接收 CPU 增加 1.54%，OOB 与重传字节增加 33.40% 和 32.92%。R1 共享末次 NAPI ID 的 30/128 条流占 29.26% 重传字节，分布不如 R2 集中。保留原候选，未进入第二轮复测。

R2 单开并行四对分别快 6.27、8.89、16.26、14.21 Gbps，配对差中位数 +11.55。整文件耗时中位数 2.286 → 1.927 秒，CPU 成本 +26.29%。按两因素交叉对比，提前准备的主效应四轮均为正，中位数 +11.63 Gbps。读取反馈主效应中位数仅 +0.16，四轮为 +1.86、+2.88、−1.53、−4.38。组合在筛选中标准差更低，但无法把稳定性归给反馈，复测选择单独提前准备。

R2 筛选的 128 条连接中，13 条共享末次 NAPI ID，占重传字节的 88.58%。当末次 ID 数分别为 6、7、8 个时，2、3、11 次传输的 OOB 中位数为 10720.5、2426、201。单开并行 OOB 总量下降 81.14%，其中第一对减少 14727，占四对净减少量约 91%。该对 ID 数同为 6，对照是三条流共享一个 ID，并行是两对各共享一个 ID。对照的 5、6、7 号连接窗口受限只有 2.6%、1.8%、0.1%，却贡献 25997124/26183548 重传字节。同为八条流各有一个末次 ID 的第三、第四对，吞吐仍提高 16.26 和 14.21 Gbps。仅凭第一对无法归因网络改善。[逐对 ID 分布](matched.csv)中 shape 以降序列出每个末次 ID 对应的连接数，数值相同仍不能控制实际执行 CPU、内存位置和整次传输的队列历史。

所有逐轮数据、标准差、配对差、主效应、交互差与 SHA 成本见[结果表](results.md)。

## 实现和实验边界

沿用[前一轮](../receive-dispatch/README.md)的两个候选。双向都是新文件，V3 明文 TCP、8 条连接、CRC32C、无压缩，16 GiB 单文件。映射在普通 /dev/shm。控制连接与数据连接均显式绑定 192.168.100.1 和 192.168.100.2，走 eno17095np0 直连。本次未运行原生 verbs、默认 auto 或第三方工具，实验结果不能代表安装默认值。

- 方案名共有的 `packed` 和 `taper` 表示分组编码与递减分段。依次为 8 × 1280、8 × 512、16 × 128 MiB。V3 租约、校验、检查点和恢复逻辑沿用前版。运行时清单间隔 16、范围批量 256，诊断组逐次核对保存次数等于检查点刷新次数加 3。数据帧为 256 KiB。R1 在接收线程直接读取，R2 走自动 4 MiB handoff。两方向不可作单因素互比。
- R1 对照 `packedsmarttaper` 采用 inline2m，回退时每帧请求可写普通页。服务端 service 依据首段的单位服务时间，为慢通道选择较短的未领取段。新 `forecast` 在长段和中段完成后更新估计，当前通道的单位成本超过至少三条其他通道的 1.15 倍且发放队首中段预计比整条待发队列的排空估计更慢，才可调换。每通道最多一次，留下至少 8 个短段。等待量仅含未领取的工作，未知速率暂用当前值，已发租约不迁移。[调度](../../../src/core/io/dynamic_file_queue.cpp)
- R2 对照 `packedstripetaper` 在 [结果表](results.md) 中简记 inline，即在消费路径同步准备大页，保留 stripe2m 的绝对文件偏移交替放置和原始领取顺序。新 `overlap` 在当前 2 MiB 已准备后，允许下一块与当前 TCP 读取和 CRC 校验重叠。每个通道最多一个待取结果，线程池最多 8 个线程。每次映射第一个区域同步准备，遇到拒绝保留按帧回退。工作不跨租约或 64 MiB 映射，取消和解除映射前等待该区域的任务退出。[范围和生命周期](../../../src/storage/mapped_file_window.cpp)
- `batch` 与 `bridge` 只改变大页拒绝后的普通页准备。两者均按 1 MiB、有界 4 个同时准备的许可。前者同步，后者可以异步领先一块。提示失败回到实际读入时缺页。页准备不会提交文件字节或跳过 DATA 校验。
- `flow` 每 4 MiB 取 TCP_INFO 与 FIONREAD。乱序增量至少 8、窗口不低且积压不足一帧时，允许用 recvmsg(MSG_WAITALL) 完成当前已验证头部限定的数据帧。下一次采样遇到积压、低窗口或采样失败立即撤销，否则无新压力时第二个间隔后解除。不开启时仍用原读法。未固定 CPU、源端口、队列、速率或缓冲大小。[准备与反馈](../../../src/storage/tmpfs_receive_pipeline.cpp) · [接收调用](../../../src/core/io/persistent_tree_transfer.cpp)

新增选项均默认关闭。服务端开关为 `CPNETFLUX_EXPERIMENTAL_TCP_TAIL`，取值为 taper、service 或 forecast。接收端 `CPNETFLUX_EXPERIMENTAL_RX_TRIAL` 分别支持 batch、bridge、overlap、flow、bridgeflow、overlapflow。只在已有实验路径的指定条件成立时使用。完整开关组合由 [run.py](../receive-sustain/run.py) 解析。

## 诊断与机制

每组均完整传输并做独立复核。transition-mech 仅开分段计时、进度桶和调换日志，diag 另开 CPU、缺页及双端采样。各模式在每种观测强度下只有一次，适合解释路径，避免与关闭诊断的四轮数据合并。

### R1 的普通页回退

|计时组|整文件 Gbps|大页覆盖 %|拒绝前 Gbps|回退后 Gbps|普通页 CPU 秒|普通页等待秒|调换次数|
|---|---:|---:|---:|---:|---:|---:|---:|
|原候选|78.71|82.40|93.24|53.43|未拆分|未拆分|0|
|同步 1 MiB|76.13|82.75|93.53|48.55|1.65|0.63|3|
|异步 1 MiB|47.48|73.24|92.12|24.29|5.27|6.37|14|
|异步 1 MiB 加反馈|58.87|82.12|93.94|23.74|3.69|4.29|4|
|只加反馈|79.76|82.28|93.71|53.39|未拆分|未拆分|2|
|大页提前一块|75.60|82.36|93.31|49.42|未拆分|未拆分|0|
|预测调度|77.87|82.65|92.48|55.86|未拆分|未拆分|1|

计时组首个异步样本覆盖较低，保留在内。以计时组首次拒绝的单调时钟和客户端起点为基准。由于该组缺少准确进度原点，用整文件耗时减最后一个桶的起始偏移约束启动偏差。拒绝前取跳过首桶且结束早于拒绝至少 50 ms 加该偏差上界的桶。回退后取起点晚于拒绝至少 50 ms、早于最先完成通道最后进度桶的完整桶。等待表示准备许可等待或等待异步结果，两者口径不同。均是多线程累计值，不能直接从整文件时间扣除。原按帧路径没有独立普通页 CPU 计数。

诊断组的首次拒绝为 ENOMEM。原候选早段、过渡段、后段、收尾分别为 93.08、70.77、58.33、40.58 Gbps。对应 OOB 为 7595、1446、0、0。后段 socket 积压中位数 65.88 MiB，发送窗口受限约 78.97%。同步分批和异步分批的后段分别为 46.73 和 24.91 Gbps。后者准备工作在接收线程可写区域获取步骤中累计约 3.27 通道秒，原候选约 1.16。异步路径后段更长，不能只按累计数推导每字节成本。大页拒绝后的持续消费和高速段的收包压力已能分开观察。拒绝原因还无法从 ENOMEM 唯一定位。普通页分批与限制并发同时引入，未单独分辨各自影响。

### R2 的准备与读取并行

计时组各模式都实现 100% 覆盖，均为 8 个不同的末次 NAPI ID。原候选 65.90，单独反馈 61.85，单独并行 77.70，并行加反馈 77.69，预测分派 67.33 Gbps。并行方案 8192 块中 7936 块提前工作，其余 256 块为映射首块。单独并行的接收 CPU 由 0.961 增到 1.218 秒/GiB，准备 CPU 由 7.09 增至 8.03 秒。物理丢弃从 0 到 1811。因此无法用缺页更少或准备本身更便宜解释提速。

|诊断组|整文件 Gbps|可写区域获取累计秒|读入 CPU 秒|准备 CPU 秒|CRC CPU 秒|末次 ID 数|反馈帧数|OOB|物理丢弃|
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
|原候选|61.57|7.75|7.14|7.34|0.45|7|关闭|4238|0|
|反馈|65.86|7.08|7.50|6.65|0.36|8|0|346|0|
|并行|71.14|1.40|11.36|8.07|0.85|8|关闭|190|932|
|两者|75.79|1.73|9.85|7.94|0.86|7|608|2365|3874|

可写区域获取秒数取每帧进入 receiveDirect 到可写缓冲回调开始的墙钟累计，含文件定位、准备或等待等。表中 CPU 秒来自线程计时。可以观察到准备工作移出消费路径后，读入和校验所消耗的 CPU 也增加了。不能把所有读入开销算成复制，或将其直接归因于 NUMA。

两者组合的 8 条流中，1、2 号共享末次 NAPI ID，按领取区间字节除以区间墙钟合计的有效速度分别为 7.44 和 8.61 Gbps，积压中位数为 1.58 和 0.57 MiB，窗口受限 43.78% 和 33.66%。两者占反馈读取 512/608，重传 4423336/9474640 字节。另有 3 条流未切换读法。单开反馈时 4096 次采样有 4088 次积压至少一帧，实际没有一次触发。单开反馈与对照的速度差不能归功于等待整帧。反馈采到的乱序计数只在开启时有意义，未开启的连接留空。末次 NAPI ID 是分组线索，不保证整段流量映射固定。

### 时间与尾部

|诊断样本|0～500 ms|500～1000 ms|1000～1500 ms|前 1.5 秒|最快 250 ms|连续 ≥90 Gbps 最长 ms|通道尾差 ms|
|---|---:|---:|---:|---:|---:|---:|---:|
|R1 原候选|93.24|92.99|72.42|86.22|94.25|1100|150|
|R1 同步普通页|70.10|82.43|84.23|78.92|94.39|350|100|
|R1 异步普通页|92.61|89.11|60.73|80.82|94.09|650|300|
|R2 原候选|69.04|71.87|67.94|69.62|73.23|0|150|
|R2 反馈|70.49|70.26|65.94|68.90|72.06|0|100|
|R2 并行|73.04|74.42|74.89|74.11|77.42|0|50|
|R2 两者|81.01|82.62|76.42|80.02|85.09|0|100|

速率单位为 Gbps，基于进度时钟的 50 ms 桶。最后一桶可能不满 50 ms。尾差为各通道最后有进度的桶的起点差。连续高速以每个桶都达到阈值为准，峰值只表示短时能力。诊断组进度时钟的原点与客户端进程启动时间有偏移。按最近的两端快照对齐，采集耗时中位数接收侧 27.11、发送侧 29.96 ms，最大 132.02、82.01 ms。计数可能跨桶刷新，不能给单次丢包定时或证明重传机制。以整次前后差为准。窗口受限为发送端 rwnd_limited_us 合计除以 busy_time_us 合计。

R1 计时组最差的异步普通页样本共抢先选走 14 个短段。预测模式在 R1 和 R2 分别调换 1 次和 4 次，每条通道最多一次。按发送日志与实际领取者交叉核验。该样本不能证明重复调换是回退变慢的原因。关闭诊断后不采集调换记录。

## 取舍与后续

本阶段保留 R2 的单块提前准备作为吞吐候选。R1 继续保留原候选。没有将任何实验模式设为默认。R1 未稳定达到 85 Gbps，R2 仍有低于 70 的轮次，双向均没有证明能跑满 100GbE。无法用这两台服务器的结果声称普通安装即可达到同等速度。

1. R2 下一步在相同的单块提前量下，单独改变正在准备的并发数，保留 8 个 TCP 消费通道。先对比按等待与单位 CPU 成本收缩并发能否保留提速，重点看共享 ID 的连接和完全不共享的连接各自的重传、物理丢弃和消费速度。需要证明健康指标也能改善。
2. R1 回退后保留按帧准备。针对可写区获取，分别对照批量和并发许可，按实际普通页字节归一化等待和 CPU，避免再次把异步调度、批量和并发混在一起。把拒绝前的高速段缓冲耗尽作为独立问题检验。
3. 本轮未证明预测分派或读反馈的独立稳定收益。暂缓扩展，先用更多自然分布的配对，在同一吞吐区间看积压、乱序与物理丢弃是否能可靠预测下一段消费能力。无需人工设置网卡或固定端口。

## 复核与重现

R1 唯一写入，输入 `98048c81fd7c99848bcb7b211ef651161c5d4d2b`。实验提交 `1ac76ed64fd42741b7b52ef0e8fc8592e8f8b18f`，R2 从明确的已提交版本快进并验收。两端 RelWithDebInfo，[构建清单](builds.csv)中包含完整源版本、配置摘要、三个程序和版本文件的 SHA-256。运行前重算实际文件哈希，比较两端配置、版本和已跟踪文件。每台机器的 293 个定向 CTest 全部通过。

在 R1 做的两次 8 GiB 本机中断恢复测试分别开启 [bridgeflow](bridgeflow.json) 和 [overlapflow](overlapflow.json)，发送端启用 forecast，接收端 inline2m。新下载为 32 段，已记录的 5440、5589 个 1 MiB 块在标准 16 段恢复中都被跳过，最终状态 committed，独立 SHA 一致。回环中断不保证遇到真实大页拒绝，也没有覆盖双机断链。另以 ENOMEM、EAGAIN 注入检查拒绝、跨映射、未完成就关闭、字节记账与回退。单元测试还覆盖反馈退出、未领取短段保留及同一通道只能提前调换一次。未变动 Beta。

现场 MTU 1500，RX 与 TX Ring 均为 1024，Combined 通道 R1 为 32、R2 为 63，拥塞控制 cubic。未改网卡、RSS、系统网络参数、系统大页策略、挂载或 CPU 亲和性，未设置限速。各批次用相同配置快照核验，只说明所检查的设置未变，可能沿用历史配置。开始前确认 BACS 结束、链路空闲与内存余量，保留双端直连路由和接口计数。每组完成后复核两端测试 tmpfs 目录已清理。

### 数据与复算

- [全部样本](trials.csv)、[分组](groups.csv)、[配对](pairs.csv)、[逐轮结果](results.md)、[分层](strata.csv)、[相同末次 ID 数标记](matched.csv)、[双端路由及计数增量](network.csv)。所有正式样本均保留，不按掉速、队列分布或丢包筛选。结果表以相同批次原候选为对照，四组按 Williams 顺序，每组每位置一次，每项两次先于另一项。确认批次两次 AB 两次 BA，独立报告。
- [逐流](flows.csv)、[分派与准备](mechanisms.csv)、[50 ms 时间轴](ticks.csv)、[分阶段](timeline/phases.csv)和[通道观测](timeline/lanes.csv)。空白表示没有该观测。正式组关闭分段计时、调换轨迹、CPU 与缺页剖析、50 ms 轮询，保留程序退出资源计数、连接关闭事件与接口前后差。正式组不由系统全局计数反推精确覆盖率、尾差或触发次数。
- 速率使用十进制 Gbps。整文件时间从启动客户端前计至其退出，含准备、连接、传输、CRC32C、检查点、等待、发布与收尾。另报加上独立目标文件复读 SHA-256 的时间与速率。预先构造测试源和源 SHA、常驻服务启动与外部观察脚本的轮询间隔不计入。CPU 秒/GiB 为接收进程 user 加 system 秒数除以 16。重传占比为发送端八条数据连接重传字节合计除以有效载荷字节。OOB 为接收端 rx_out_of_buffer，物理丢弃为 rx_discards_phy，分别统计。接口计数与 TCP 统计来自不同层，不能直接相加解释每一个重传。
- R1 原始记录位于下列 A 目录各 rx- 组，R2 发送端的原始日志在对应节点同名目录。这里仅保存已去除服务端其它日志的分派记录，不保存 payload 与可执行文件。复算需使用本仓库的当前分析脚本及原始记录。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality
A=$D/artifacts
P=docs/experiments/receive-sustain
Q=docs/experiments/receive-capacity
N=docs/experiments/receive-transition
O=$(mktemp -d)
mkdir -p "$O/timeline"
cp "$N"/*.txt "$O/"
python3 -B "$N/check.py" "$A" "$O" transition-mech1 transition-mech2 diag-transition1 diag-transition2 bare-transition1 bare-transition2 bare-transition-confirm2
PYTHONPATH="$Q:$P" python3 -BP "$Q/phases.py" "$O/timeline" "$A"/rx-{diag-transition1,diag-transition2}
python3 -B "$N/tables.py" "$O"
python3 -B "$N/verify.py" "$O"
for x in "$O"/*.csv "$O"/timeline/*.csv "$O/results.md"; do cmp "$x" "$N/${x#"$O"/}"; done
```

### 构建和实验命令

重跑实验使用上面的实验提交，按[前版构建清单](../receive-capacity/README.md)要求分别生成两端 artifacts 下的版本目录与 id 文件，检查配置和哈希完全一致。使用已有的同配置构建目录，R1 完成后再验收 R2。两次恢复测试在 R1 空闲时单独运行。

```bash
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j 16
ctest --test-dir build -R 'PersistentDirectoryBatchTest|ManifestSerializationWorkTest|DownloadManifestEncodingCacheTest|DownloadManifestTest|WorkExecutorTest|DynamicFileQueueTest|FramedDataSocketTest|TmpfsPagePipeline|ReceiveLocality|MappedFileWindow|MappedCollapse|automatic_download|ReceiveHandoff|TmpfsReceive|PersistentTreeRangeTest|TransferSessionTest|DownloadSessionTest|[Cc]heckpoint|[Rr]esume|PersistentDataSessionTest|TreeTransferOptionsTest' --output-on-failure
python3 -B "$Q/recovery.py" build bridgeflow
python3 -B "$Q/recovery.py" build overlapflow
```

仅在 R1 按下表逐组执行。重跑使用未用过的 tag，前缀保持一致。复算时替换原组名并从发送端同名日志中仅提取监听开始标记和 CPNETFLUX_TAIL 记录。方向 forward 表示 R2 接收。

|tag|方向|种子|group|
|---|---|---:|---|
|transition-mech1|reverse|601|double:1:packedsmarttaper,packedsmartbatchtaper,packedsmartbridgetaper,packedsmartflowtaper,packedsmartoverlaptaper,packedforecasttaper,packedsmartbridgeflowtaper|
|transition-mech2|forward|603|double:1:packedstripetaper,packedflowstripetaper,packedoverlapstripetaper,packedoverlapflowstripetaper,packedforecaststripetaper|
|diag-transition1|reverse|605|double:1:packedsmarttaper,packedsmartbatchtaper,packedsmartbridgetaper|
|diag-transition2|forward|607|double:1:packedstripetaper,packedflowstripetaper,packedoverlapstripetaper,packedoverlapflowstripetaper|
|bare-transition1|reverse|609|double:4:packedsmarttaper,packedforecasttaper,packedsmartflowtaper,packedforecastflowtaper|
|bare-transition2|forward|611|double:4:packedstripetaper,packedoverlapstripetaper,packedflowstripetaper,packedoverlapflowstripetaper|
|bare-transition-confirm2|forward|613|double:4:packedstripetaper,packedoverlapstripetaper|

```bash
export CPNETFLUX_RX_VERSION=1ac76ed64 CPNETFLUX_RX_ARTIFACTS="$A"
CPNETFLUX_RX_DIRECTION="$direction" CPNETFLUX_RX_RANDOM_SEED="$seed" python3 -Bu "$P/run.py" "$tag" "$group"
python3 -B "$P/audit.py" "$A/rx-$tag"
# 只对有计时的组执行，在发送端提取，保留顺序
grep -E '^gridftp_control_server listening|CPNETFLUX_TAIL' "$A/rx-$tag/1ac76ed64.log" |
    sed 's/^gridftp_control_server listening.*/start/' > "$O/$tag.txt"
```
