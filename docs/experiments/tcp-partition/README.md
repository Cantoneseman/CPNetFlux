# 25 GB 单文件 TCP 接收和分配实验

R1 表示 R770-1 **接收**，R2 表示 R770-2 **接收**。25,000,000,000 B = 23.2831 GiB。普通 /dev/shm，新文件，8 条直连数据连接，明文 V3 TCP、CRC32C，分段检查点 256 块，清单间隔 16，独立 SHA-256 复读。不要求更改网卡、MTU、队列、RSS、系统 TCP、大页策略、挂载、绑核或限速。两端快照是本轮前后对照，保留历史设置，不能证明是出厂状态。没有使用原生 verbs。

## 一、首次建页

布局探针和两台机器的编译指纹见 local.id 和 layout*.csv。输入 68aeaa5cc44ed24d5eeaa27f3667fccaf962af51。每次 8 线程，共 2 GiB，每帧写 256 KiB，同一策略下保持总字节、每线程字节和逻辑偏移集相同。block 为每线程连续区，interleave 按 2 MiB 轮转，local 先按执行 CPU 所在节点和线程排序再分配连续区，merge 为八个临时文件再并行复制为单文件。R1 只有一个可用节点，local 不构成跨节点实验。记录线程 CPU、缺页和合并成本，所有布局核验内容。按各轮与 block 的配对时间差百分比取中位数。

|策略|接收机|交错|按节点排序|拆分再合并|
|---|---|---:|---:|---:|
|直接写|R1|+2.39%|+2.02%|+122.22%|
|直接写|R2|−3.50%|+1.42%|+88.72%|
|同步准备|R1|+0.34%|+0.72%|+129.06%|
|同步准备|R2|−0.51%|−0.04%|+109.31%|

同步准备四组总时间中位数依次为 R1 0.2623、0.2632、0.2625、0.6008 秒，R2 0.6409、0.6361、0.6439、1.3459 秒。独立 perf 组含检查和解除映射。R2 三个同文件组同时含入缓存与锁慢路径的栈分别命中 1523/2997、1485/2963、1357/2863，含 shmem_add_to_page_cache 的栈 1875、1819、1716。这些事件可在同一栈出现，不能相加。共享文件首次建页与锁竞争一致，调整同一地址集合的次序没有稳定消除成本。不使用拆文件方案。

### 受控 TCP 单文件

8cbab2514dfcef904351e9407ebe7d440e5cff48，两端 343 项通过。跨通道的租约分配保持不变，只在各自持有的 64 MiB 映射中改变同步提示顺序，每组最多八个 4 MiB 子区，限制在完整 2 MiB 范围。local 按执行位置优先某个条带奇偶性，不能保证实际页落点。每条普通页提示仍是 256 KiB。不跨映射、未授租约或最后短帧。人为统一在文件偏移 19,998,441,472 后转普通页，覆盖均为 79.9938%，和自然供应分开。各项各一轮诊断，数值仅用于筛选。

|接收|同步|连续分区|交错|按本地条带排序|仅 2 个普通页许可|
|---|---:|---:|---:|---:|---:|
|R1|78.97|70.16|69.43|69.85|47.82|
|R2|55.38|58.06|56.22|49.95|41.95|

2 个许可带来累计等待 R1 8.636、R2 10.582 线程秒，首末通道末帧差都到 450 ms。R2 连续分区普通页累计 CPU 从 9.41 降到 5.27 秒，但 OOB 从 509 到 2745，R1 失速。没有把这组结果引入默认路径。

## 二、读取和复制

诊断 diag-budget 两对 AB/BA。表中时间均为接收进程或分项线程 CPU 秒/GiB。prep 是显式大页准备。auto 在 readv 内按需缺页，不能将其解释为纯复制，也不能将分项直接换算为关键路径收益。

|接收|模式|Gbps|进程|帧头|载荷|CRC|状态|租约|prep|
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
|R1|auto|56.99|1.083|.009|.997|.020|.002|.005|0|
|R1|原候选|83.85|.630|.009|.293|.046|.002|.008|.237|
|R2|auto|23.61|2.765|.008|2.657|.020|.002|.006|0|
|R2|原候选|65.85|1.409|.013|.786|.042|.002|.007|.508|

原候选 R1 为 packedsmarttaper，R2 为 packedoverlap6stripetaper。两端自然覆盖约 99.992%。R1 各有 45,334、63,289 次载荷短返回，R2 为 342、1422 次。原候选 R1 两次第一秒合计 16,597 次 OOB 占 22,569 次的 73.5%，第二秒 5,503 次，之后 469 次。首秒 92.69 Gbps，末帧间隔均 200 ms。R2 第一秒合计仅 5 次，发送端按忙碌时间加权 rwnd 受限约 99%，尾差均 150 ms。按 50 ms 桶合并两端时间戳，取最近的计数，统计可能滞后跨桶。queue_peak_so_far 是累计水位峰值，active 是该桶有完整帧的通道数。时间轴适合区分阶段，不能从相近计数指认丢包或 ACK 的因果链。

独立 149 Hz cycles:pp 接收进程采样。cycles.csv 分类依据完整栈，readv_copy 包含复制路径内触发的缺页和锁等待，symbols.csv 的叶函数另报。R2 auto 中锁慢路径占 31.21%，_copy_to_iter 7.40%，shmem_add_to_page_cache 5.13%。原候选 _copy_to_iter 35.44%，kernel_init_pages 23.75%，collapse_file 10.25%。IRQ 只覆盖采样进程上下文，系统软中断另见 50 ms 统计。无证据将所有读取 CPU 归入最后一次复制。保留当前 256 KiB DATA，禁用历史合读。既有设备和数据分割能力约束下未尝试改动驱动或接收队列来启用零复制。

### 分离数据段的 V3 内存基准

同版工具接收相同逻辑数据，mm 和 cold 为预触页、冷匿名，map 和 fresh 为预触页、冷普通 tmpfs 共享映射，均用 V3 工作租约和直接目标读，CRC32C 和独立 SHA 一致。无文件检查点与发布，只用来估计成本。源数据生成在连接前。total 从接收端开始准备算到数据段结束，SHA 单列。perf stat 50 ms 内存控制器窗口剔除首 100 ms 和末 50 ms，减同机空闲背景，再按数据段时长估算每 GiB 有效载荷对应的物理读、写 GiB 和 UPI 百万数据 flit。CP 的 imc-budget 则为整个客户端计数，包含启动、准备和发布。都是整机计数，未将 UPI 折算为跨插槽有效载荷字节。八线程内存基准 3 次中位 R1 读/写/复制 117.22/159.58/75.24 GiB/s，R2 63.65/39.43/22.48 GiB/s。内存带宽受落点、访问模式与 CPU 影响，不是 TCP 理论上限。

每类两次正反序。R1 匿名热/映射热/匿名冷/映射冷数据段中位 85.84/80.56/75.78/61.36 Gbps，R2 66.87/64.12/55.29/25.54。R2 预触映射也有 3998004、4129295 次轻缺页，不能当成无缺页纯复制；R2 映射冷、热载荷读取 CPU 上界为 2.579、0.907 秒/GiB。R1 两项为 1.010、0.380。预热额外耗时 12.5～16.1 秒，不能用于报文件成绩。R1 原候选 _copy_to_iter 命中 578/2329，清零 398/2329，collapse_file 244/2329。CP imc-budgetb 每 GiB 读写 R1 auto 1.23/1.09、原候选 2.20/1.83，R2 auto 2.09/1.90、原候选 1.63/2.15，后者 UPI 从 181.02 到 305.10 百万 flit。每种仅 1 次系统统计，不能直接推算可节省的时间。imc-budget2 初批中途触发 BACS 检查，整批不入选。

### 先验回放

每方向 7 个非 auto 诊断样本，共 56 条通道，混合了受控与自然输入，不作独立盲测。用 250～700 ms 内的 ACK 增量、应用交付和首租约平均成本预测下一租约 64～128 MiB，落后三个同伴 15% 以上算慢。replay.csv 包含接收积压、rwnd 和重传，按端口对匹配，不能仅按一个本地端口。R1 真实慢 23 条，单 ACK 命中 14/23，单完成速度 14/17，双条件 13/14。R2 真实慢 17 条，分别 10/19、8/12、7/10。加应用交付确认不改变命中数。回放使用到全部已完成首租约，在线只能看到已完成的子集，不能保证同样精度。没有证据把重传或窗口受限单独定义为慢通道。

### 本轮选项和边界

- place 在调用点采样接收线程的 NUMA 节点，仅改变 stripe2m 的内存偏好，失败保留条带，不绑核。单节点不测无效别名。
- drain 在 32 帧中有至少 8 帧短返回且无整帧积压时，仅下一组 32 帧在经验证的当前 DATA 内等待。之后强制回到 readv 重新观察。保留短读循环和 CRC，不读下一帧。
- blend 每 16 个成功 2 MiB 范围观察准备、等待和 TCP 窗口、乱序、积压，共享的只读 OOB 与 buddyinfo 最多约每 50 ms 更新。持续准备代价高且空闲估算低时转普通页，或在 ENOMEM/EAGAIN 后前进 32、64 MiB 再探，每租约最多两次。压力时关闭预备重叠，消费受阻时须连续两窗才恢复。最多一项异步操作，借用映射先排空。接收端用自身接收窗口和乱序作为本地信号，精确 rwnd_limited 和重传来自发送端，未增加跨端协议信令。joint 同时启用上述三项。
- ack 仅修改发送调度。TCP_INFO 采样在首长租约约 250 和 700 ms，按每 16 块检查，超过 100 ms 容差放弃。ACK 速率和已完成服务速度均被至少三条通道超过 15% 才尝试调换一次，只能从未领取的第 17～31 段选择。25 GB 的第 10 段比第 9 段短 2 MiB，不能当真短尾。原 service 算法保持不变，因此 ack 相对原候选也包含此筛选和次数上限。重传字节与受限时间只作诊断。

## 三、同版双向正式验收

代码 e21bf65e66b008cd9276ed1ad8bec817bc99bb17，两端 347/347，程序与构建指纹一致。25 GB 本地中断后从 32 分段切到默认 V3 的 16 分段恢复，恰好跳过 12,884,901,888 B，最终连续文件、末帧 113152 B 和独立 SHA-256 均通过。见 blend/resume.json。

以下正式组关闭阶段跟踪、CPU 细分、perf 和时间轴，各租约关闭时只保留一次整数字节计数。整文件从客户端启动至进程结束，包含连接、准备、等待、检查点、发布和收尾，Gbps = 200/秒。固定数据集生成、启动服务和源文件预先取 SHA 在计时外，另报接收后独立复读。对照每轮随机排列，下一轮反向，四轮使每一对的先后次序各占两次。比较的是相同批次和相同构建，配对差是同轮各模式减原候选。样本标准差描述四次波动，不是置信区间。各指标独立取中位，丢弃、失败、OOB 按四轮累计，重传占比为累计重传字节除以 100 GB。rwnd 分母为八条数据连接的发送忙碌微秒之和。大页覆盖按成功 collapse 字节计，auto 没有显式请求，不等于内核不可能选择大页。诊断另跑单轮，首末通道最后一帧间距与连续高速时长均按 50 ms 桶。R1 单节点无独立 place 组，joint 中的偏好不改变落点。


### R1 接收 · bare-blend1

|方案|四轮 Gbps|中位数|样本标准差|逐对差值|配对差中位|胜次|
|---|---|---:|---:|---|---:|---:|
|auto|58.30 / 58.74 / 56.00 / 56.66|57.48|1.30|-30.35 / -28.85 / -32.32 / -25.47|-29.60|0|
|原候选|88.65 / 87.59 / 88.32 / 82.13|87.95|3.06|—|—|—|
|组合|86.32 / 88.58 / 88.64 / 87.54|88.06|1.09|-2.33 / 0.99 / 0.32 / 5.41|0.65|3|
|混合控制|88.31 / 85.54 / 86.67 / 88.62|87.49|1.44|-0.34 / -2.05 / -1.65 / 6.50|-0.99|1|
|交付调度|84.95 / 87.46 / 86.63 / 89.37|87.05|1.84|-3.70 / -0.13 / -1.69 / 7.25|-0.91|1|
|短读处理|88.64 / 88.05 / 87.97 / 87.58|88.01|0.44|-0.01 / 0.46 / -0.35 / 5.46|0.23|2|

|方案|进程 CPU 秒/GiB|轻缺页|覆盖 %|失败合计|rwnd %|OOB 合计|物理丢弃|重传字节 %|SHA 秒|含复读 Gbps|
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
|auto|1.081|6133572|0.000|0|99.08|569|0|0.00084|16.12|10.21|
|原候选|0.584|36451|99.992|0|25.83|36231|9|0.05243|15.64|11.17|
|组合|0.642|31246|99.992|0|7.64|64410|73|0.09323|15.64|11.16|
|混合控制|0.652|29242|99.992|0|7.35|56364|97|0.08165|15.64|11.16|
|交付调度|0.593|36290|99.992|0|21.80|57646|0|0.08340|15.64|11.15|
|短读处理|0.587|36144|99.992|0|23.01|58536|126|0.08481|15.64|11.16|

|独立诊断|整文件|首秒|次秒|最快 250 ms|连续 ≥90 时长 ms|末帧差 ms|载荷 CPU 秒/GiB|大页准备 CPU 秒/GiB|覆盖 %|
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
|原候选|85.81|92.81|90.30|94.77|750|150|0.281|0.234|99.992|
|组合|87.54|93.11|91.06|94.50|450|150|0.300|0.258|99.992|
|混合控制|86.06|92.65|88.57|93.97|700|150|0.335|0.235|99.992|
|交付调度|88.05|92.48|92.15|95.24|800|100|0.269|0.228|99.992|
|短读处理|88.11|91.49|91.56|94.09|750|100|0.287|0.233|99.992|

### R2 接收 · bare-blend2

|方案|四轮 Gbps|中位数|样本标准差|逐对差值|配对差中位|胜次|
|---|---|---:|---:|---|---:|---:|
|auto|22.86 / 24.29 / 24.70 / 23.31|23.80|0.85|-56.02 / -40.48 / -51.23 / -54.61|-52.92|0|
|原候选|78.87 / 64.77 / 75.93 / 77.92|76.93|6.52|—|—|—|
|组合|46.34 / 46.90 / 73.74 / 41.93|46.62|14.51|-32.53 / -17.88 / -2.20 / -35.99|-25.20|0|
|混合控制|75.77 / 67.30 / 69.90 / 70.13|70.02|3.57|-3.10 / 2.52 / -6.03 / -7.79|-4.57|1|
|本地偏好|48.06 / 49.19 / 73.13 / 49.92|49.56|12.06|-30.82 / -15.58 / -2.81 / -28.00|-21.79|0|
|交付调度|76.34 / 72.26 / 72.75 / 69.35|72.51|2.87|-2.53 / 7.49 / -3.18 / -8.56|-2.86|1|
|短读处理|73.87 / 66.74 / 63.11 / 74.84|70.31|5.66|-5.00 / 1.97 / -12.83 / -3.07|-4.04|1|

|方案|进程 CPU 秒/GiB|轻缺页|覆盖 %|失败合计|rwnd %|OOB 合计|物理丢弃|重传字节 %|SHA 秒|含复读 Gbps|
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
|auto|2.755|6142512|0.000|0|99.88|0|0|0.00004|17.26|7.79|
|原候选|1.207|38330|99.992|0|70.40|15836|0|0.02299|16.98|10.10|
|组合|1.774|1109766|82.380|54|98.91|2940|0|0.00458|16.49|9.70|
|混合控制|1.255|35822|99.992|0|73.03|19933|440|0.02961|17.01|10.04|
|本地偏好|1.687|1356712|78.358|3|99.42|578|0|0.00092|16.31|9.84|
|交付调度|1.291|38426|99.992|0|83.31|21448|257|0.03152|16.93|10.14|
|短读处理|1.352|38737|99.992|0|93.33|4794|0|0.00699|16.94|10.11|

|独立诊断|整文件|首秒|次秒|最快 250 ms|连续 ≥90 时长 ms|末帧差 ms|载荷 CPU 秒/GiB|大页准备 CPU 秒/GiB|覆盖 %|
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
|原候选|63.87|66.59|67.08|68.26|0|150|0.830|0.506|99.992|
|组合|44.10|46.95|49.10|49.49|0|150|0.998|0.371|69.122|
|混合控制|67.20|71.75|70.90|73.65|0|150|0.722|0.489|99.992|
|本地偏好|71.62|66.91|83.06|89.81|50|200|0.667|0.512|99.992|
|交付调度|68.86|74.76|71.55|77.52|0|100|0.663|0.544|99.992|
|短读处理|73.37|77.23|77.10|80.66|0|100|0.646|0.486|99.992|

### 决定

- R1 短读处理显著减少了单次诊断的短返回，但正式组 CPU 没下降，OOB、物理丢弃均增加。组合组配对差中位 +0.65 Gbps，OOB 多 28179，进程 CPU 多约 10%。保留原路径。R1 的 89.37 Gbps 是单轮结果。
- R2 所有变体的配对差中位均为负。短读组 OOB 较低但吞吐和 CPU 退化。无预算本地偏好三次节点 1 空闲量耗尽，第四种情况即第三轮结束尚余 924 个，覆盖 99.992%，吞吐 73.13 Gbps。组合诊断 8240 个成功落点样本中 8232 个在节点 1，首次拒绝约 2840 ms，之前首秒已只有 46.95 Gbps。不能只归因于后续回退。虽然全机仍有余量，三轮低覆盖组合总共失败 54 次。此时有界重探没有救回吞吐。没有把 R2 在本批与历史批次间的差异记作软件收益。
- 新发送端每方向诊断均采到 8 个 ACK 信号。R2 没有触发调换，R1 观测到第 16 段与第 17 段间的调换。正式组没有逐租约 trace，不能把组间差值认作一次调换带来的增益。未迁移已发租约。
- 单独补测 R2 数据段。map 进程轻缺页 4129078，整机 numa_hint_faults 4129026，local 2602226，迁移 1526800。mm 分别 131125、131072、131072、0。两者预热均已触碰全部页面。现场 R1 自动 NUMA 平衡为 0，R2 为 1。强相关而非逐页跟踪。普通新文件的缺页含首次分配，不能都算成 NUMA 提示。诊断不计入正式验收。

## 四、双节点准备余量

只为两节点 stripe2m 且启用消费线程偏好的新实验设置文件级提示预算。打开文件时读取 Normal 区 order≥9 的 2 MiB 等价单元，分别扣除 128 个估算余量。两个节点均有余量时累计请求差不超过 256 个。耗尽预算后回条带，读取失败不强制任何策略。未持有锁进行内核分配。它只约束软件请求，不保证物理落点，估算值随负载变化。per-node 先验是为了避免一侧耗尽，不是锁定内存。未更改系统 NUMA 设置。

代码 9d243cfdaad71cc06986335c689c10c0d9d554a4，两端 348/348 通过，程序 SHA 和构建 SHA 见 reserve/9d243cfda.id。本阶段是单独批次，仅 R2 接收，下面每一对都使用相同二进制。不能把本次原候选 78.68 与上轮 76.93 的差当成改进收益。


### R2 接收 · bare-blendguard2

|方案|四轮 Gbps|中位数|样本标准差|逐对差值|配对差中位|胜次|
|---|---|---:|---:|---|---:|---:|
|原候选|80.23 / 77.48 / 79.87 / 71.39|78.68|4.09|—|—|—|
|本地偏好|46.84 / 57.81 / 78.58 / 57.84|57.82|13.26|-33.39 / -19.68 / -1.29 / -13.55|-16.61|0|
|有预算偏好|77.01 / 73.34 / 77.90 / 78.88|77.45|2.42|-3.23 / -4.15 / -1.97 / 7.49|-2.60|1|

|方案|进程 CPU 秒/GiB|轻缺页|覆盖 %|失败合计|rwnd %|OOB 合计|物理丢弃|重传字节 %|SHA 秒|含复读 Gbps|
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
|原候选|1.194|38622|99.992|0|84.49|2579|7601|0.01549|16.93|10.27|
|本地偏好|1.390|1915456|69.185|8|98.39|5442|1930|0.01084|16.40|10.13|
|有预算偏好|1.221|38412|99.992|0|84.57|5035|9195|0.02194|17.08|10.16|

|独立诊断|整文件|首秒|次秒|最快 250 ms|连续 ≥90 时长 ms|末帧差 ms|载荷 CPU 秒/GiB|大页准备 CPU 秒/GiB|覆盖 %|
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
|原候选|72.44|80.00|75.80|84.84|0|100|0.608|0.497|99.992|
|本地偏好|75.79|77.52|82.70|86.45|50|100|0.626|0.452|99.992|
|有预算偏好|73.99|81.83|78.25|84.95|0|150|0.623|0.498|99.992|

### 归因与后续

预算组与无预算偏好逐对差值为 +30.17、+15.53、−0.68、+21.05 Gbps，中位 +18.29，CPU 秒/GiB 配对差中位 −0.150。无保护组低覆盖的三次，节点 0 剩余 72、9、0 个等价单元，节点 1 尚有 9368、9383、9381 个。这次与上批相反，不能硬编码节点编号。无保护的第二轮有 3 次 major fault，保留在结果内。预算组四次均无 collapse 失败，结尾两节点各自至少剩 1908、3265 个等价单元。独立诊断中 551 次偏好重定向，首地址节点采样 5832/6088，差 256，未证明全部字节的实际归属。

预算组落后同批原条带 3/4 对。相对原条带，CPU、重传比例、OOB 和物理丢弃均偏高。物理丢弃和 OOB 属于不同计数器，不能相加或将任一种视为 CP 独占。两次原条带批次的物理丢弃也不同，不能跨批次作差归因。结论仅为避免消费位置集中造成的严重退化，未超过既有条带。新选项保持关闭。正式组与诊断组合计 104 次 25 GB 文件完整校验，含 64 次关闭细粒度诊断的正式传输。另有 18 次隔离传输和单机恢复测验。所有入选文件样本无换页进出，接口无 CRC 错误，未达到持续 100 Gbps。

优先保留条带作为双节点参照，下一步在不改变分配顺序的情况下，单独按实际页落点调整下一次消费的执行选择。记录每个 2 MiB 区域的首地址落点、载荷线程执行节点、NUMA 提示缺页、TCP 复制栈和单位 CPU 成本的联合分布。R1 先评估首秒 50 ms 压力窗口里 OOB 与每队列收包和 softirq 的先后关系，控制器不能只追逐瞬时速率。发送端 ack 试验没有稳定净收益，先单独对齐真正短尾选择条件和调换上限，再考虑跨端反馈。没有将单轮回放命中率或 CPU 样本份额换算成可承诺收益。

## 复核与重跑

所有命令从 R770-1 项目根目录执行。原始 JSON、两机快照、时间线、perf 栈和构建指纹留在两机 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality，原始文件未入库。budget、blend、reserve 各自保留 trials.csv 逐轮值、summary.csv 范围与标准差、pairs.csv 配对差、links.csv 路由与接口、flows.csv 分通道计数、intervals.csv 分时段、phases.csv 分阶段。原始 50 ms 的 ticks.csv 可通过下列命令重建。配对摘要以原候选为参照，pairs.csv 还包含与另一参考模式的配对。CPU 为接收进程 user + system，host_cpu_gib 为整机忙碌时间；perf 和 imc 进程包有采样命令，不以其进程开销验收。每轮 trial 的 SHA256 列是原始 JSON 的摘要，payload 列是文件摘要。节点 MemFree 等为 KiB，2m 为 Normal 大块折算的等价单元，不能保证成功分配，系统整理和 NUMA 统计为全机差分。以当前审计脚本重跑旧版会增加后来补充的列，旧版未导出的指标不能按实测零解释。

```bash
set -euo pipefail
D=/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality
A=$D/artifacts
B=$D/partition
Z=docs/experiments/tcp-partition
P=docs/experiments/receive-sustain
O=docs/experiments/receive-first-touch
T=$(mktemp -d "$B/recheck.XXXXXX")
python3 -B "$O/audit_inode_layout.py" "$Z"/layout{1,2}.csv
python3 -B "$Z/layout_stats.py" "$B" "$T/layout_stats.csv"
python3 -B "$Z/audit_tcp.py" "$A" "$T/budget" 8cbab2514 diag-partition{1,2} diag-budget{1,2} perfcycles-budget{1,2} imc-budgetb{1,2}
python3 -B "$Z/copy_cost.py" "$A" "$B" "$T/budget" copy25
python3 -B "$Z/audit_tcp.py" "$A" "$T/blend" e21bf65e6 diag-blend{1,2} bare-blend2 bare-blend1
python3 -B "$Z/copy_cost.py" "$A" "$B" "$T/numa" copy-numa
python3 -B "$Z/audit_tcp.py" "$A" "$T/reserve" 9d243cfda diag-blendguard2 bare-blendguard2
for x in blend reserve;do
    python3 -B "$Z/compare.py" "$T/$x"
    python3 -B "$Z/format_tables.py" "$T/$x"
done
```

新实验应选择未占用的 tag，保留相同类别前缀和 -budget、-partition 或 -blend 以启用低频页计数。仅在两机空闲、BACS 停止、同提交同配置编译、核实两端 build-info 与三个产品程序、内存基准及版本目录的 SHA 后启动。禁止覆盖历史输出。按各自版本的 .id 恢复构建设置，使用已核实的构建目录。先用 68aeaa5cc 对应的探针在各机分别编译，确认 SHA 相同，再单机串行运行无参数探针。锁与 IMC 独立组使用如下命令，每台机器串行执行。

```bash
g++ -O2 -std=c++20 -pthread "$O/inode_layout_probe.cpp" -o "$T/layout"
sha256sum "$T/layout"
# 与 cc76a50982f67b65bbe9fc37b8173ec2cf6f51eb272f66e0a1b537339c7c3b3d 核对后执行
"$T/layout" > "$T/layout.csv"
(
B=$T
mkdir "$B/locks"
cd "$B/locks"
events=uncore_imc/cas_count_read_sch0/,uncore_imc/cas_count_read_sch1/,uncore_imc/cas_count_write_sch0/,uncore_imc/cas_count_write_sch1/,unc_upi_rxl_flits.all_data
sudo -n perf stat -a --per-socket -x, -e "$events" -o idle.stat -- sleep 1
for m in block interleave local merge;do
 sudo -n perf record -q --no-buildid-cache -F 499 -e cycles:pp -g -o "$m.data" -- /usr/bin/setpriv --reuid="$(id -u)" --regid="$(id -g)" --init-groups --no-new-privs "$B/layout" "$m" sync > "$m.csv"
 sudo -n perf stat -a --per-socket -x, -e "$events" -o "$m.stat" -- /usr/bin/setpriv --reuid="$(id -u)" --regid="$(id -g)" --init-groups --no-new-privs "$B/layout" "$m" sync > "$m-stat.csv"
 echo "$m"
done
)
```

```bash
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build -j 16
ctest --test-dir build -j 1 -R 'cpnetflux_v3_memory_smoke|PersistentSessionTest|PersistentDirectoryBatchTest|ManifestSerializationWorkTest|DownloadManifestEncodingCacheTest|DownloadManifestTest|WorkExecutorTest|DynamicFileQueueTest|FramedDataSocketTest|TmpfsPagePipeline|ReceiveLocality|MappedFileWindow|MappedCollapse|automatic_download|ReceiveHandoff|TmpfsReceive|PersistentTreeRangeTest|TransferSessionTest|DownloadSessionTest|[Cc]heckpoint|[Rr]esume|PersistentDataSessionTest|TreeTransferOptionsTest' --output-on-failure
sha256sum build/{cpnetflux,cpnetflux-gridftp-server,cpnetflux-tree-download-client,build-info.json,cpnetflux-v3-memory-bench}
# 仅 R1 的本地恢复测试，25 GB 源和目标共需超过 54.3 GB 空间
python3 -B docs/experiments/receive-25gb/resume25.py build --joint
# 复制实验，先在每台机器用独立空目录运行 measure.py
export CPNETFLUX_RX_VERSION=$(git rev-parse --short=9 HEAD)
python3 -B docs/experiments/receive-capacity/measure.py "$T/mem1"
# 将 R2 对应的 bandwidth.csv 和 idle.json 放在 $T/mem2/
python3 -Bu "$Z/copy_run.py" "$T" copy25 mm map fresh cold cold fresh map mm
CPNETFLUX_RX_DIRECTION=forward python3 -Bu "$Z/copy_run.py" "$T" copy-numa map mm
```

文件互传在 R1 以如下命令模板逐行运行，实际原始参数列于下表。run.py 自动校验源与目标 SHA、连接身份和 BACS，完成后另外核对 network identical True。每行对应各自提交，性能与诊断绝不混合。

```bash
CPNETFLUX_RX_DIRECTION=$direction CPNETFLUX_RX_RANDOM_SEED=$seed python3 -Bu "$P/run.py" "$newtag" "$spec" </dev/null
```

|版本|原始 tag|方向|随机种子|spec|
|---|---|---|---:|---|
|8cbab2514|diag-partition2|forward|802|gb25:1:syncpackedoverlap6stripetaper,blockpackedoverlap6stripetaper,interleavepackedoverlap6stripetaper,localpackedoverlap6stripetaper,gatepackedoverlap6stripetaper|
|8cbab2514|diag-partition1|reverse|803|gb25:1:syncpackedsmarttaper,blockpackedsmarttaper,interleavepackedsmarttaper,localpackedsmarttaper,gatepackedsmarttaper|
|8cbab2514|diag-budget2|forward|804|gb25:2:auto,packedoverlap6stripetaper|
|8cbab2514|diag-budget1|reverse|805|gb25:2:auto,packedsmarttaper|
|8cbab2514|perfcycles-budget2|forward|808|gb25:1:auto,packedoverlap6stripetaper|
|8cbab2514|perfcycles-budget1|reverse|809|gb25:1:auto,packedsmarttaper|
|8cbab2514|imc-budgetb2|forward|812|gb25:1:auto,packedoverlap6stripetaper|
|8cbab2514|imc-budgetb1|reverse|813|gb25:1:auto,packedsmarttaper|
|e21bf65e6|diag-blend2|forward|835|gb25:1:packedoverlap6stripetaper,placepackedoverlap6stripetaper,drainpackedoverlap6stripetaper,blendpackedoverlap6stripetaper,jointpackedoverlap6stripetaper,ackpackedoverlap6stripetaper|
|e21bf65e6|diag-blend1|reverse|836|gb25:1:packedsmarttaper,drainpackedsmarttaper,blendpackedsmarttaper,jointpackedsmarttaper,ackpackedsmarttaper|
|e21bf65e6|bare-blend2|forward|841|gb25:4:auto,packedoverlap6stripetaper,placepackedoverlap6stripetaper,drainpackedoverlap6stripetaper,blendpackedoverlap6stripetaper,jointpackedoverlap6stripetaper,ackpackedoverlap6stripetaper|
|e21bf65e6|bare-blend1|reverse|842|gb25:4:auto,packedsmarttaper,drainpackedsmarttaper,blendpackedsmarttaper,jointpackedsmarttaper,ackpackedsmarttaper|
|9d243cfda|diag-blendguard2|forward|853|gb25:1:packedoverlap6stripetaper,placepackedoverlap6stripetaper,reservepackedoverlap6stripetaper|
|9d243cfda|bare-blendguard2|forward|854|gb25:4:packedoverlap6stripetaper,placepackedoverlap6stripetaper,reservepackedoverlap6stripetaper|
