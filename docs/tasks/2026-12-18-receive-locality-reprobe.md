# 接收侧重新探测策略实验

## 任务范围

为接收 handoff 的连续 locality miss 停止规则增加一个默认关闭的实验选项。现有连续三次 miss 后停止行为保持为缺省行为。启用实验选项时，停止后每 64 MiB 重新采样一次执行节点。若发现当前 lane 又运行在首选 NUMA 节点之外，则继续冷却。若重新采样发现运行在首选节点，则恢复一次 handoff，让 HandoffPool 将后续接收交给首选节点上的 worker。

同时输出停止次数、重新探测次数、成功恢复次数和失败探测次数，保证 A/B 能解释调度事件。

## 非目标

- 不改变默认自动 handoff 策略。
- 不改绑核、NUMA 策略、RSS/RPS/RFS、网卡队列、TCP 参数、挂载点或内核参数。
- 不以吞吐单项决定保留策略，必须合并 CPU、缺页、节点执行字节、网络计数和 SHA-256。
- 不把 R770-1 上的样本直接当生产 readiness 结论。

## 验收标准

- 重新探测间隔不配置时，Cursor 行为与当前 3 次连续 miss 后停止一致。
- 只接受实验值 64 MiB 或 256 MiB，非 TCP handoff 路径拒绝启用。
- 成功重探时恢复必须发生在 frame 边界，socket/lease 所有权和错误传播语义不变。
- 新增确定性单元测试覆盖禁用、失败重探、成功恢复和再次停止。
- R1/R2 固定同一提交和构建配置，相关 CMake/CTest 通过，build-info 与二进制 SHA 一致。
- A/B 使用相同正向 16 GiB V3 TCP 单文件、8 连接、普通 /dev/shm、CRC32C、全量独立 SHA-256。

## 受影响文件

- include/cpnetflux/config/tmpfs_receive_mode.h
- include/cpnetflux/config/tree_transfer_options.h
- include/cpnetflux/core/io/receive_handoff.h
- include/cpnetflux/core/io/persistent_tree_transfer.h
- src/apps/download_cli.cpp
- src/core/io/tree_transfer_client.cpp
- src/core/io/persistent_tree_transfer.cpp
- tests/unit/mapped_file_window_test.cpp
- tools/perf/CPNetFlux 接收 locality runner


## 本轮完成记录（2026-12-17）

- 输入代码提交：`0f152f9ca3fc8d839825bcbde7ad52caeb77fe1f`
- 实验验收命令：
  `cmake --build build --target cpnetflux_unit_tests cpnetflux -j 32`
  `ctest --test-dir build -R 'ReceiveLocality|MappedFileWindowTest' --output-on-failure`
- R1、R2 均通过，21/21。
- 有效 A/B 共 8 组配对，16 次 16 GiB 全量 SHA-256 校验通过。
- prep 中位数 36.300 Gbps，prep-reprobe64 中位数 41.623 Gbps，配对百分比中位数 +9.96%，6 组提升、2 组下降。
- R1/R2 起止网络快照逐字节相同，临时路径清理 receipt 均为 true。
- 报告：`/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/reprobe-results.md`
- 报告 SHA-256：`eac0c9316f62f47ce8af31bbb746537f9c3afde8a0cb5d923157d0f8accec1a6`
- runner：`/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/reproduce_locality.py`
- runner SHA-256：`796c4e83cdc4b77acbb3026b5dbcb96aee57d2e7a1808155f50cc06b0051381b`
- 主要观察：在 stop events 多、CPU 执行节点偏离 pool preferred node 的配对中，重探测组降低了接收线程 CPU 并提高吞吐。仍需更多重复验证，策略继续默认关闭。
- 后续交接：累积至少 20 组随机交错配对；补充每个 range 的 stop/re-probe 时间序列和 wall time；继续分析 `_copy_to_iter`、`shmem_add_to_page_cache` 采样；在下一次互传前，按新 HEAD 重新配置、构建并核对 R1/R2 的 build-info 和二进制 SHA。


## 20 组后续记录（2026-12-17）

- 最终输入代码提交：`bbf4e8b397c92f632999faea9a7b4ab4f4ba7a14`
- 重新配置、双端构建和相关 CTest：R1、R2 均通过 21/21。
- 两端源提交、CMake 配置摘要、build-info 和核心二进制 SHA 相同。
- 累计 20 组 prep/prep-reprobe64 配对，40 次 16 GiB SHA-256 全验证。
- preferred node 匹配的 19 组中，重探测有 13 组吞吐提升、6 组下降，配对中位数约 +2.91%。
- 基线触发 locality stop 的样本中，重探测常将 Node 0 执行比例拉回 preferred node，并降低接收 CPU。基线未触发 stop 时没有稳定收益。
- 一组重探测出现 40 次尝试、仅 6 次成功，说明必须加入失败上限与退避后再评估默认行为。
- 最终实验报告：`/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/reprobe-results.md`
- 报告 SHA-256：`eac0c9316f62f47ce8af31bbb746537f9c3afde8a0cb5d923157d0f8accec1a6`
- runner SHA-256：`796c4e83cdc4b77acbb3026b5dbcb96aee57d2e7a1808155f50cc06b0051381b`
- 下一项实验：给失败探测加连续失败上限和退避，比较 64 MiB、256 MiB、无重探测三组，并记录每个 range 的时间序列。策略默认继续关闭。


## 20 组交接记录

- 交接输入提交：`bbf4e8b397c92f632999faea9a7b4ab4f4ba7a14`
- 20 组 prep/prep-reprobe64 配对全部完成，共 40 次 16 GiB SHA 验证。
- 20 组文档按 preferred node 分层。19 组 preferred node 匹配，重探测 13 组提升、6 组下降，配对中位数 +2.91%。
- 主要收益出现在 baseline 有 locality stop 的样本，baseline 无 stop 的正常路径没有稳定收益。
- 在失败频繁的样本里 probe 尝试会产生额外开销。下一步应实现连续失败上限和退避，保持默认关闭，再测试 64 MiB、256 MiB、off。
- 综合报告路径：`/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/reprobe-results.md`
- 报告 SHA-256：`eac0c9316f62f47ce8af31bbb746537f9c3afde8a0cb5d923157d0f8accec1a6`
- runner SHA-256：`796c4e83cdc4b77acbb3026b5dbcb96aee57d2e7a1808155f50cc06b0051381b`

## 后续阶段范围（2026-12-17）

### 任务范围

给默认关闭的 locality 重探测增加有限重试和指数退避。初始冷却沿用实验配置的 64 MiB 或 256 MiB。每次连续失败后，下次冷却距离加倍，最多尝试三次连续失败，之后本 range 停止重探测。成功恢复后清零失败计数并恢复初始距离。未知执行节点直接停用重探测，避免基于不完整拓扑反复切换。

为每个接收 range 记录 locality stop、重探测尝试、成功、失败和停用事件。事件带已处理字节偏移、range 内经过时间、采样节点、连续失败数和下一次探测距离。记录只在显式启用实验重探测时产生，设定上限并统计丢弃事件数。逐 range 的已有 wall time 与这些事件合并分析。

实现后以随机交错顺序比较 off、64 MiB、256 MiB 三种设置。单次仍为正向 16 GiB V3 TCP 单文件传输，完成独立 SHA-256 校验。先跑小批确认事件和回退语义，再扩展配对数量。默认策略保持关闭。

### 非目标

- 不改变默认 handoff 或 TCP 配置。
- 不调整网卡、系统网络、NUMA 绑核、内核参数或文件系统设置。
- 不把诊断采样期间的成绩作为无采样吞吐结果。
- 不凭一个大文件 A/B 批次推断一般链路 readiness。

### 验收标准

- 无重探测时现有游标行为保持不变。
- 重探测最多连续失败三次，间距按初始距离的 1、2、4 倍增长，第三次失败后本 range 不再探测。
- 成功后恢复初始间距和失败计数。
- range 事件按偏移和经过时间排序，未知拓扑、事件上限和 JSON 输出都有确定性测试。
- R1/R2 固定相同提交和构建配置，相关构建与 CTest 通过，build-info 和二进制 SHA 核对一致。
- A/B 顺序随机交错，记录每个 range 的 wall time、事件序列、CPU、minor faults、NUMA 执行字节、网络计数、重传和独立 SHA-256。

### 受影响文件

- include/cpnetflux/core/io/receive_handoff.h
- include/cpnetflux/core/io/persistent_tree_transfer.h
- src/core/io/persistent_tree_transfer.cpp
- tests/unit/mapped_file_window_test.cpp
- tools/perf/CPNetFlux 接收 locality runner
- docs/tasks/2026-12-18-receive-locality-reprobe.md


## 退避策略实测记录（2026-12-17）

- 输入代码提交 658b58c6d0fb87348b4c5411ac9724c7f163c321。
- 验收命令在 R1、R2 均完成。cmake -S . -B build；cmake --build build --target cpnetflux_unit_tests cpnetflux -j 32；ctest --test-dir build -R 'ReceiveLocality|MappedFileWindowTest' --output-on-failure。CTest 两端均为 25/25。
- R1 到 R2 正向传输，16 GiB 单文件，V3 TCP，8 个自动连接、8 路文件并行，CRC32C，普通 /dev/shm。prep 条件表示自适应页面准备和自动 handoff 开启，重探测关闭。64 MiB 与 256 MiB 条件只改变重探测间距。
- 随机种子 20261217，12 组随机交错配对，共 36 次完整传输。所有传输结果通过，目标数据与源数据的完整 SHA-256 一致。
- 配置摘要 SHA-256 为 ea6d4f57bf7910024a118d9d38455f9008a84014c481aea7c3595f83eac39b8a。两端 cpnetflux SHA-256 为 367ded880976cf924dc9f633dfcd7107abd61838478511a7ec907cf1dd014bb2。build-info SHA-256 为 353e1e0705ac0ddf87466e0126fac5c896feb5b1d4793a285bfab69344592647。
- 吞吐中位数为 prep 45.374 Gbps，64 MiB 44.267 Gbps，256 MiB 43.200 Gbps。相对 prep 的配对中位变化分别为 -3.04% 和 -4.26%，分别有 3/12 和 4/12 组提升。
- prep 基线发生 locality stop 的 3 组中，64 MiB 配对变化为 -13.4%、+37.1%、+17.4%；256 MiB 为 +22.6%、+22.8%、+12.1%。基线没有 stop 的 9 组无稳定收益。
- 64 MiB 累计 50 次探测，20 次成功、30 次失败，6 个 range 达到连续失败上限。256 MiB 累计 13 次探测，12 次成功、1 次失败。事件丢弃数为 0。
- 三种条件的接收 worker minor faults 中位数都约为 413 万。重探测没有减少缺页次数。首选节点为 Node 0，Node 1 执行占比中位数为 0.15%、0.97%、0.18%。
- 三种条件页面准备数据相同。每次传输准备 331,350,016 字节，约占 16 GiB 文件的 1.93%；旁路 16,848,519,168 字节，约占 98.07%。每次有 79 个 4 MiB 准备批次和一次 guard exit。页面准备 worker minor faults 为 80,896，CPU 中位数约 0.263 秒。
- R1/R2 开始和结束的网络配置快照逐字节一致，TCP 数据 socket 结束统计未观察到重传。R2 rx_out_of_buffer 中位增量在三个条件下分别为 111、123、62.5，最高达到 2958，与吞吐没有稳定单调关系。该硬件计数不作为 TCP 丢包的证据。
- 有效结果报告位于 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/artifacts/backoff-results.md，SHA-256 为 e8f1856263429baf4df39dbb30452d96ee003746606607c1b70b3e798ea32649。
- 实验 runner 位于 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/reproduce_locality_backoff.py，SHA-256 为 bbe69e03ef0f61b2db7c4e6ca5c29060352052ce8b59572a49d4043cfc1c0602。
- rx-backoff 是一次参数格式错误的启动尝试，在生成数据集之前退出。没有传输数据，两端清理 receipt 为 true，前后网络快照一致。该次启动不计入 36 次有效传输。

## 下一阶段范围（页面准备控制器研究）

### 任务范围

给自适应页面准备增加可观测性，记录每次 guard 判断的原因、连续慢窗口、当时并发上限、接收等待和 CPU 成本。用这些数据确认 16 GiB 中约 98% 的页面为什么绕过准备，再提出默认关闭的受控策略实验，评估增加准备覆盖率能否降低接收 worker minor faults 与端到端时间。

### 非目标

- 不修改默认 guard 门限和自动 handoff 行为。
- 不改变网卡、路由、TCP、NUMA、挂载点或内核参数。
- 不把本轮重探测的局部收益解释为整体吞吐提升。
- 不单凭准备字节数决定保留策略，必须同时看接收 CPU、worker CPU、页错误、NUMA 执行量、range 时间、网络计数和 SHA-256。

### 验收标准

- guard exit 能区分 CPU/网络压力与乱序相关原因，并记录触发窗口与并发上限。
- 默认路径的控制行为与现有逻辑一致。
- 新增确定性单元测试覆盖各类停止原因、没有停止和单次慢窗口。
- R1/R2 同提交同配置构建，相关 CTest 全部通过，build-info 和二进制 SHA 一致。
- 后续对照使用随机交错的正向 16 GiB V3 TCP 单文件，完整 SHA-256 通过并保留每个 range 的页面准备和事件时间序列。

### 受影响文件

- include/cpnetflux/storage/tmpfs_receive_pipeline.h
- src/storage/tmpfs_receive_pipeline.cpp
- src/core/io/persistent_tree_transfer.cpp
- tests/unit/mapped_file_window_test.cpp
- 页面准备实验 runner
- docs/tasks/2026-12-18-receive-locality-reprobe.md


## 2026-12-17 页面准备 guard 遥测记录

- 输入提交为 `4eb8227cf3f10ccc6500bd4e5b2fa847e70abe7c`。R1、R2 使用同一提交、CMake 配置摘要、build-info 和三个可执行文件 SHA-256。
- 两端相关 CTest 均通过 38/38。测试命令为 `ctest --test-dir build -R 'TmpfsPagePipeline|ReceiveLocality|MappedFileWindowTest' --output-on-failure`。
- 用途是验证 guard 事件遥测，不改变默认 guard 或网络配置，也不作为性能对比。
- 正向完成 3 次 16 GiB 单文件 V3 TCP 传输，8 连接、8 路并行、CRC32C。三次均完成独立 SHA-256 校验。
- 吞吐为 37.313、41.582、25.359 Gbps，中位数 37.313 Gbps。样本只有 3 次且离散较大，不作为稳定性能基线。
- 每次共 16 个 1 GiB 接收范围。前 8 个范围累计预备 331,350,016 字节，即 316 MiB 和文件的 1.93%。后 8 个范围没有预备。旁路 16,848,519,168 字节，占 98.07%。每次执行 79 个 4 MiB 准备批次。
- 每次保留 2 个 guard 窗口，丢弃事件为 0。一个范围在连续 2 个慢窗口后停止，停止时并发上限为 5。另一个范围记录了 1 个慢窗口后继续。
- 停止原因 mask 1 表示压力与 CPU 成本同时成立。mask 13 表示压力与 CPU 成本、乱序与 CPU 成本、乱序与接收等待同时成立。
- 进程树 minor faults 约为 422 万次，页面预备 worker 记录 80,896 次 minor faults，major faults 为 0。当前运行没有关闭准备或新策略的对照，不能据此判断准备对缺页或吞吐的净效果。
- TCP socket destroy 事件记录到少量重传。每次 R1 聚合为 49–257 次、38–333 KB 重传字节。R2 的 `rx_out_of_buffer` 增量为 0、153、206。网络起止快照完全一致，tmpfs 清理 receipt 均为 true。
- 源码确认 `PageFile` 的控制器和 bypass 状态按目标 inode 共享。一个接收范围连续两次触发 guard 后，后续范围也不会再提交页面预备任务。实测每次前 8 个范围预备、后 8 个范围旁路，与共享状态的控制路径相符。
- 结果报告位于 `/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/artifacts/page-guard-results.md`，SHA-256 为 `eb1c4fd4e993dbfe5120d42746f65d4661a6527836974b75d20506c696bc4f64`。
- runner 位于 `/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/reproduce_page_guard.py`，SHA-256 为 `f07f0b07e81a0a2d6e867d20252fbac9b192ef1038b01e4d84be23979cefa3b0`。


## 下一阶段范围（按范围隔离页面准备 guard）

### 任务范围

新增默认关闭的实验策略，让 guard 慢窗口计数和停止状态按接收范围隔离。一个范围停止后，只旁路本范围剩余的页面预备任务，同一文件中的其他范围仍可继续。保持现有共享 PageWorkers、每 inode 的并发预算和总 worker 数上限，避免把 guard 范围变更与更高准备并发混在同一实验里。默认策略、当前环境变量行为和生产运行路径保持不变。

### 非目标

- 不改变现有默认 guard 阈值、V3 数据路径和自动 handoff 行为。
- 不调整 TCP、网卡、路由、RSS、NUMA、CPU 亲和、挂载点或内核参数。
- 不增加共享 worker 数或每 inode 的并发预算。
- 不把单次吞吐或 guard 事件相关性当作收益证明。

### 验收标准

- 默认关闭时现有文件级 guard 的行为、JSON 和测试保持不变。
- 实验模式下单个范围达到停止条件后只停止该范围，兄弟范围仍可预备。
- 共享并发上限、映射 lease 所有权、异常传播、完成校验和取消清理语义保持不变。
- 新增确定性单元测试覆盖同范围连续慢窗口停止、兄弟范围继续、并发预算上限和已有默认行为。
- R1/R2 同提交同配置构建，相关 CTest 全部通过，build-info 和二进制 SHA 一致。
- 随机交错比较现有文件级 guard 与范围级实验。每次为正向 16 GiB V3 TCP 单文件，完成 SHA-256，并记录吞吐、准备与旁路字节、写线程和准备 worker faults、CPU 与等待、range wall time、重传、网卡计数、快照及清理 receipt。

### 受影响文件

- include/cpnetflux/storage/tmpfs_receive_pipeline.h
- src/storage/tmpfs_receive_pipeline.cpp
- include/cpnetflux/storage/mapped_file_window.h
- src/storage/mapped_file_window.cpp
- src/core/io/persistent_tree_transfer.cpp
- tests/unit/mapped_file_window_test.cpp
- 页面准备实验 runner
- docs/tasks/2026-12-18-receive-locality-reprobe.md

## 范围级页面准备 A/B 结果与决策（2026-12-17）

- 固定代码提交：`436a933cdd277155b7e89c90cacd0821db3ce216`。R1/R2 的 CMake 配置摘要、build-info 和三个可执行文件 SHA-256 一致。相关 CTest 两端均通过 39/39。
- 结果报告：`/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/artifacts/rx-pagescope-6/pagescope-results.md`，SHA-256 `e26b9a6d13d9e056cd4072869103ef19f1dba295bd06cdcad3257549b9d2378d`。runner SHA-256 `c90c2e71c373a5c9ddc6effd5f73fcfa8c67edaa81b20bc9f808ec858edfb14f`。
- 六组随机交错的 16 GiB 正向传输，文件级 guard 中位数 41.221 Gbps；范围级 guard 为 25.013 Gbps。范围级模式 6/6 组下降，配对变化中位数 -40.19%。12 次传输都通过协议、字节数和独立 SHA-256 校验，网络配置起止快照一致，两端 tmpfs 均清理成功。
- 文件级模式每次准备 316 MiB，范围级模式准备 4,160 MiB；范围级每次有 16 个 guard stop。页面准备 worker minor faults 中位数从 80,896 增至 1,064,960，但进程树 minor faults 仍约 422 万。范围级模式没有降低总缺页，且接收进程系统 CPU、重传字节和 R2 `rx_out_of_buffer` 增量更高。`rx_out_of_buffer` 是设备计数，不解释为 TCP 丢包。
- 决策：范围级 guard 保持显式 opt-in，不进入默认策略；不继续扩大范围级准备量。现有文件级 guard 保持原行为。

### 下一阶段任务范围：页面准备净收益对照

用同一固定提交和现有自动 TCP handoff，在普通 /dev/shm 上随机交错比较 CPNETFLUX_TMPFS_PREPARE=handoff_adaptive 与不设置 CPNETFLUX_TMPFS_PREPARE。两组均使用 CPNETFLUX_TMPFS_WINDOWS=1，只改变页面准备是否启用，保持八连接、八路文件并行、CRC32C、V3 TCP、正向 16 GiB 单文件及显式直连 bind。两组报告都必须显示 handoff_readv_bytes=16 GiB 和 4 MiB handoff 检查间隔。显式设置 CPNETFLUX_TMPFS_PREPARE=off 会禁用自动 handoff，不作为无准备对照。

### 非目标

- 不修改默认下载路径、TCP handoff、页面 guard 门限、网卡/系统网络、CPU 亲和、NUMA、挂载点或内核参数。
- 不把页面准备线程的缺页减少等同于总接收缺页减少。
- 不把单批结果解释成 100 Gbps 或生产 readiness。

### 验收标准

- 至少六组随机交错配对，完整记录阶段时间、总进程 minor/major faults、准备 worker faults/CPU/等待、接收 CPU、NUMA 执行量、TCP 重传、R2 设备计数和网络快照。
- 每次均完成 16 GiB V3 TCP 传输、八连接和 CRC32C，外部 SHA-256 与源文件一致；两组的 handoff 字节数和检查间隔相同。
- R1/R2 清理 receipt 均为 true，开始与结束网络快照逐字节一致。
- 若准备组未在吞吐和接收 CPU 上出现稳定净收益，则停止这条准备策略的调参，转向接收端首次 shmem 分配竞争的其他设计。

### 受影响文件

- 外部实验 runner `/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/reproduce_page_guard.py`
- 本任务记录


## 无准备对照的路径修正（2026-12-17）

- 固定提交 6099d1a4d5a208cec9d4f850d8a598fbfb980fa5 上完成六组随机交错。12 次 16 GiB 传输均通过 V3/TCP、八连接、CRC32C、独立 SHA-256；清理 receipt 为 true，网络配置起止快照一致。
- 结果报告 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/artifacts/rx-prepnet-6/prepnet-results.md，SHA-256 e24ea1371f45e40b545cc751afe27f9851761f4093cd322a8858bacde3277cec。本批 runner SHA-256 f811f456ae588a809a9960b8ea6184ed5daffb8e44696b4abd8c5197cf72d368。
- 复核发现该批的 CPNETFLUX_TMPFS_PREPARE=off 条件同时令 handoff_readv_bytes=0、handoff 间隔为 0；自适应准备条件则是全量 16 GiB、4 MiB 间隔。该批比较的是两个不同接收路径，不能归因页面准备净收益。原始 JSON 和报告保留为诊断记录，不纳入后续策略判断。
- 该批自适应准备中位吞吐 33.618 Gbps，显式 off 中位 25.797 Gbps，6/6 配对前者较快。因 handoff 不匹配，这一差异不作为准备收益证据。
- 后续无准备组必须完全不设置 CPNETFLUX_TMPFS_PREPARE，并逐笔断言两组的 handoff_readv_bytes 均为 16 GiB、receive_handoff_interval_bytes 均为 4 MiB。

### 修正后的下一阶段验收

- 在两端固定同一已推送提交和构建配置，build-info、二进制 SHA-256 一致，相关 CTest 通过。
- 先确认 R2 的 BACS receiver.py 批次退出，再确认直连 TCP 端口无外部连接且连续 60 秒网卡字节增量低于 64 KiB。
- 随机交错六组 handoff_adaptive 与 PREPARE 未设置，每组保持相同自动 handoff、普通 tmpfs、V3 TCP、八连接和八路文件并行。
- 完成独立 SHA-256、range/CPU/缺页指标、重传、设备计数、前后网络快照与清理检查；若 BACS 在 CP 样本期间重新启动，相关样本作废并停止本批。

## 下一阶段任务范围（tmpfs 大 folio 小型能力验证，2026-12-17）

### 任务范围

在 R770-1 与 R770-2 的既有普通 /dev/shm 上，使用独立短时探针验证匿名用户级映射建议和 MADV_COLLAPSE 对小文件页分配的实际效果。探针至少比较默认首次写入、仅 MADV_HUGEPAGE、一个 4 KiB 种子页后 MADV_COLLAPSE、全范围首次写入后 MADV_COLLAPSE，以及没有种子页时直接 collapse 的负对照。每个目标范围为 2 MiB 对齐的独立 tmpfs 区域，执行顺序随机化。

逐次记录 syscall 返回值和 errno、collapse 和后续写入的墙钟及 CPU 时间、minor/major faults、映射的 ShmemPmdMapped 与 RSS、系统 ShmemHugePages 和 thp_file 计数、数据校验、文件大小、临时文件清理结果。验证 MADV_COLLAPSE 是否确实创建大 folio，不能只看 syscall 返回成功。两端独立顺序运行，不发起网络传输。

### 非目标

- 不修改 THP sysfs、内核启动项、/dev/shm 挂载、NUMA 或网络配置。
- 不在 CPNetFlux 生产路径引入 MADV_HUGEPAGE 或 MADV_COLLAPSE。
- 不把 2 MiB 探针的结果当作大文件吞吐结论。
- 不执行全文件级大页分配，不占用大量 tmpfs，不并行运行探针。
- 不把移动到 collapse 阶段的缺页或零页成本从端到端成本中排除。

### 验收标准

- R1、R2 固定源码输入提交 52d8b67b5fc231df786999356f40a6e0ecd4cd80，内核版本和 THP/tmpfs 策略逐端留档。
- 探针源文件和命令在实验目录留档，SHA-256 可复核。
- 每种条件至少 6 次随机交错重复，两端结果都能通过整段数据校验并清理临时文件。
- 报告明确列出 errno、ShmemPmdMapped、缺页、collapse 成本与后续写入时间。若两个节点任一不能生成可确认的大 folio，则停止这一机制，不写 CP 源码。
- 若大 folio可稳定创建，再单独规划默认关闭的 CP 接收试验，包含 collapse 本身、建连、校验、网络接收、发布与独立 SHA 的端到端成本。

### 受影响文件

- 本任务记录 docs/tasks/2026-12-18-receive-locality-reprobe.md
- 外部探针与结果目录 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/artifacts/large-folio-probe

## tmpfs 大 folio 小映射实测（2026-12-18）

- 探针实验输入为 CPNetFlux 源码 52d8b67b5fc231df786999356f40a6e0ecd4cd80。R1 随后仅增加了研究范围文档提交 f9e9f95c3f9a0d622547757dc1b6d5d472a377a6，没有改动探针涉及的源码。R2 仍停在源码提交 52d8b67。探针不链接 CPNetFlux 二进制。
- 两端均为 Linux 7.0.0-44-generic。shmem_enabled 为 [never]，2 MiB enabled 为 [inherit]，全局 THP 为 [madvise]，既有 /dev/shm 挂载项为 rw,nosuid,nodev,inode64,usrquota。
- 探针构建命令为 g++ -std=c++20 -O2 -Wall -Wextra -Werror large_folio_probe.cpp -o large_folio_probe。两端源文件 SHA-256 相同，为 896987a3001ef904e46f6de658f0b827f70daca8f57cc510fc454a5ce7d7ba6c，二进制 SHA-256 均为 91d96752613953902107451713490d6a17568f90bb24147076ec10e060582180。
- 每端随机交错六轮，比较默认首次写、MADV_HUGEPAGE、单个种子页后 collapse、完整首次写后 collapse、空范围直接 collapse。每轮 5 个全新 2 MiB tmpfs inode，共 30 个有效样本。所有写入均完整读回校验，verified=1，全部临时对象清理成功。
- 默认首次写入分别产生 512 或 514 次轻微缺页。MADV_HUGEPAGE 六次建议均返回成功，但仍是 512 次缺页、ShmemPmdMapped=0。空范围直接 collapse 六次均返回 EINVAL。先写一个 4 KiB 页后，MADV_COLLAPSE 在两端各 6/6 成功；VMA 的 ShmemPmdMapped 为 2,048 KiB，/proc/meminfo 的 ShmemHugePages 与 ShmemPmdMapped 在映射存活期间各增加 2,097,152 bytes（2,048 KiB）。完整首次写后再 collapse 也能形成映射，但 collapse 前的 512 次缺页仍已发生。
- 计入种子写、collapse 与完整 2 MiB 覆盖后，R1 中位耗时从默认的 0.6319 ms 降到 0.2294 ms，六组配对中位变化为 -63.7%。R2 从 0.5797 ms 降到 0.2307 ms，配对中位变化为 -61.2%。两端 collapse-seed 条件总轻微缺页均为 1 次，collapse 后覆盖阶段为 0 次。该结果只适用于单线程 2 MiB tmpfs 探针，不是 CP 吞吐或网络对照结论。
- /proc/vmstat 的 THP 事件计数是全系统口径，部分负对照期间有后台增量，因此不用于逐样本因果判断。大 folio 证据使用映射自身的 ShmemPmdMapped 和存活期间的 shmem 计数。
- 首轮结果文件由于把 proc/meminfo 的 byte 值标成 KiB，保留为 r770-1-6-unlabeled-units.csv 和 r770-2-6-unlabeled-units.csv，不纳入统计。按正确单位重跑后的 R1 原始结果 SHA-256 为 2af1fc491e865ae1e279539430011788e8963e922e40bc9d64537690cd9b6086，R2 原始结果 SHA-256 为 ad4ac72d71504cdd81baf4803e9343b1168479e172d2704efe9b815ea2777784。文件分别位于两端 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/artifacts/large-folio-probe/。
- 决策是 MADV_HUGEPAGE 在当前普通 tmpfs 策略下不值得接入。单页种子加 MADV_COLLAPSE 进入下一项并行规模探针。它在 CP 接收模式中的收益、线程竞争和端到端成本尚未测量。

### 下一阶段任务范围（8 路首次分配规模探针）

#### 任务范围

在 R1、R2 分别以同一 1 GiB O_TMPFILE tmpfs 单文件和 8 个固定不重叠写入 lane，比较普通首次写入与单页种子加 MADV_COLLAPSE。后者按 2、4、16、64 MiB 的批次处理，每个 2 MiB 子区间先触碰一页，再 collapse，随后用确定性数据完整覆盖该批次。六轮内随机交错条件。

记录全阶段墙钟和 CPU、种子、collapse、覆盖的分项时间、轻微与主要缺页、shmem 大 folio映射量、故障 errno、整文件内容校验以及临时文件清理。批次成本与最后覆盖时间均计入总时间，固定单文件布局、8 路并行度和写入字节量。

#### 非目标

- 不改网络、CPU 亲和、NUMA、THP sysfs、内核参数、挂载和现有配置。
- 不增加拷贝合并，不接入 CPNetFlux 运行时代码。
- 不把本机 tmpfs 探针直接解释成网络吞吐。
- 不把 seed 或 collapse 阶段移出总耗时。

#### 验收标准

- 同一探针源码在两端逐字节一致，记录 SHA-256、内核策略及运行命令。
- 每端各条件至少六个随机交错样本，每个样本的整文件数据校验成功并清理目标。
- 报告列出不同批次的全成本、faults 和大 folio映射比例。
- 若任一端任一 collapse 批次出现数据错误、未计入准备成本或稳定退化，则先停下定位，不进入 CP 代码。
- 若两端都有稳定净收益，再为 CPNetFlux 写默认关闭的实现范围和端到端验收计划。

#### 受影响文件

- 本任务记录 docs/tasks/2026-12-18-receive-locality-reprobe.md
- 外部探针与结果目录 /home/Su/experiments/CPNetFlux/2026-12-18-large-folio-parallel

## 8 路 tmpfs 大 folio规模实测（2026-12-18）

- 固定 CPNetFlux 源码输入提交 7bdf7ae269eade1ce0c6381ae98441a54af3c264。探针源文件 SHA-256 在两端均为 c11aa456e25308867a009c717531e2deb4c5fb4097e6634c052cac013f0ee495，二进制 SHA-256 均为 ba7f7652e9491d415c37ac27f9fdb8493e22d3e2481dd86ba969d21f3acb8442。
- 构建命令为 g++ -std=c++20 -O2 -Wall -Wextra -Werror large_folio_parallel.cpp -o large_folio_parallel。测试单个 1 GiB O_TMPFILE、8 个固定不重叠写入 lane。比较普通首次写和 2、4、16、64 MiB collapse 批次。每个 collapse 批次先为每个 2 MiB 子区间触碰一页，再调用 MADV_COLLAPSE，随后完整覆盖数据。随机交错 6 轮，每端 30 次样本。
- 两端 30/30 样本均通过完整数据验证和临时文件清理。所有 collapse 批次均零失败，整份 1 GiB 的 ShmemPmdMapped 为 1,048,576 KiB，ShmemHugePages 增量为 1,073,741,824 bytes。默认首次写的 VMA 没有 shmem PMD 映射。试验结束后两端 shmem 巨页计数回到零，/dev/shm 空间恢复到基线。
- R1 各策略端到端本地写入中位耗时分别为默认 135.362 ms、2 MiB 批次 29.471 ms、4 MiB 35.055 ms、16 MiB 38.670 ms、64 MiB 40.782 ms。相对默认的配对中位变化分别为 -78.3%、-74.1%、-71.4%、-69.8%。轻微缺页从 262,152 降至 520。
- R2 各策略端到端本地写入中位耗时分别为默认 147.401 ms、2 MiB 批次 80.384 ms、4 MiB 109.351 ms、16 MiB 133.906 ms、64 MiB 140.433 ms。配对中位变化分别为 -45.3%、-25.6%、-12.7%、-4.8%。默认组有一个 339.643 ms 样本，其余结论按随机配对中位数计算。轻微缺页从 262,152 降至 520。
- 这是本机 tmpfs 写入探针，不是 TCP 传输结果。它在 8 路同 inode 写入下复现了轻微缺页和本地总耗时大幅下降。该探针没有采样页缓存锁。当前选用 2 MiB 作为内部 collapse 粒度，工作队列仍沿用项目 4 MiB 批次，每个任务内部处理两个大 folio。
- 结果脚本位于两端 /home/Su/experiments/CPNetFlux/2026-12-18-large-folio-parallel/。R1 原始结果 SHA-256 为 b6623e7b10516bb07f97ecf38cdb23c8847ab1194df3baf3b7d84f42980b9ee3，R2 为 0cf4280f07d2e9fbd74bb516bd1888df899dfa3b7c39824b86368891eb97d7b9。

### 下一阶段任务范围（CPNetFlux 默认关闭的大 folio接收试验）

#### 任务范围

在 V3 自动 TCP tmpfs 直收中新增默认关闭的 CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO=collapse2m 模式。每个 4 MiB 准备任务由现有 PageWorkers 异步执行。线程为每个 2 MiB 文件区间准备一个可写种子页，随后调用 MADV_COLLAPSE。正常 DATA 仍由现有 readv 写入。准备成本、映射对齐、线程等待和任何回退都必须进入同一份阶段统计。

实验模式只允许用于新建普通 tmpfs 目标、自动 V3 明文 TCP、CRC32C、直接接收和 2 MiB 对齐的范围。续传、TLS、原生 RDMA 和竞争的文件写入策略拒绝启用。页准备 worker 使用现有自动选择的目标内存节点策略，不绑 CPU、不改主机网络或内核设置。映射无法安全对齐或内核拒绝 collapse 时回到原始直接接收并记录旁路字节。

#### 非目标

- 不更改默认下载行为、handoff 间隔、TCP、网卡、sysctl、THP 全局策略或 /dev/shm 挂载。
- 不让实验模式成为 V3 外的执行路径，不更改已认证数据、检查点、续传或最终发布语义。
- 不把本地 tmpfs 探针性能等同为网络带宽提升。

#### 验收标准

- 默认未设置该变量时，相关文件传输路径与现有代码一致。
- 单元测试覆盖 2 MiB 对齐、4 MiB 双区间 collapse、种子写入不被计为已认证数据、unsupported/ENOMEM 回退、range 尾部和映射关闭前排空。
- R1 修改、提交并推送后，R2 快进到同一提交。双端相同 CMake 摘要、build-info、二进制 SHA 和相关 CTest 均通过。
- 在 16 GiB 单文件、8 连接、8 路并行、CRC32C 和普通 /dev/shm 上，随机交错比较变量未设置与 collapse2m。正向和反向各至少 6 组，全量 SHA-256、网络快照、双端 TCP 重传、接收缓冲、设备计数和清理收据都要通过。
- collapse 组若在两方向未能稳定降低端到端时间或接收端 CPU，保持默认关闭并停止调参。任何校验或回退差异立即停止样本。

#### 受影响文件

- include/cpnetflux/storage/tmpfs_receive_pipeline.h
- src/storage/tmpfs_receive_pipeline.cpp
- include/cpnetflux/storage/mapped_file_window.h
- src/storage/mapped_file_window.cpp
- src/core/io/persistent_tree_transfer.cpp
- tests/unit/mapped_file_window_test.cpp
- 接收端性能实验 runner
- 本任务记录 docs/tasks/2026-12-18-receive-locality-reprobe.md

## 大页接收试验实施与验收

### 先复核普通页预备对照

在 52d8b67b5fc231df786999356f40a6e0ecd4cd80 重新比较 handoff_adaptive 与完全不设置 CPNETFLUX_TMPFS_PREPARE。R1 到 R2 每次 16 GiB，随机种子 20261221。两组逐笔均有 16 GiB handoff_readv_bytes 和 4 MiB receive_handoff_interval_bytes。12 次文件均通过 CRC32C 和独立 SHA-256，配置快照一致，临时目录已清理。

| 指标中位数 | 普通页自适应预备 | 未设 PREPARE |
|---|---:|---:|
| CP 吞吐 Gbps | 45.888 | 45.934 |
| 接收进程轻微缺页 | 4,221,326 | 4,222,194 |
| 接收 worker CPU 秒 | 20.108 | 19.831 |
| 预备 worker 轻微缺页 | 80,896 | 0 |

未设 PREPARE 在 3/6 对中更快，逐对吞吐变化中位数 +0.78%。保留第六对 30.308 与 46.269 Gbps。预备线程承担了部分缺页，但进程总缺页几乎没变。没有据此修改默认策略。报告在下述 D 的 artifacts/rx-prepnet-clean-6/prepnet-results.md，SHA-256 为 fa57575467bbfb7667552331828775fa88279f3e5d5eac141ed7c75df2829685。reproduce_page_guard.py 的 SHA-256 为 243a3c611f54dda5facdf4f590ae4af7aaaa72b891f0b9e6fab9938c03077691。

### 代码和构建

输入 30bd1e56044301c03815e4328a35c8f536c25be2，R1 提交并推送 61c034b41dbb28ac0d00c8aeabca97c3f57cc6a6，origin 同分支回读一致。R2 从 GitHub 快进到该 SHA。两端均已检查无已跟踪文件改动。R1 另有两份既有未跟踪任务文档，保持原样。

- CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO=collapse2m 只在指定实验中启用。4 MiB 预备任务最多处理两个完整 2 MiB 区间。每段用 MADV_POPULATE_WRITE 准备首个 4 KiB 页再 MADV_COLLAPSE，避免对数据做种子写入。只在仍由自己占有的匿名保留区内做对齐映射。普通 mmap 回退仍会检查虚拟地址对齐。
- 仅预备映射不增加已接收或已认证字节。实际接收与 CRC32C 仍使用既有 V3 路径。每个映射最多一个在途预备任务，关闭前排空。同一文件首次内核拒绝后停止派发，已入队任务仍会完成，因此可记录多次失败。剩余完整 DATA 直接接收。记录合并尝试、完成字节、错误码、旁路字节及预备时间和 CPU。
- 跨 NUMA 节点的机器沿用 CPNetFlux 原有的线程级 MPOL_PREFERRED 逻辑，尊重已有非默认策略。没有手工绑核、指定 NUMA 节点或修改系统策略。两端均未更改网卡、TCP、THP、挂载或内核参数。该对照不能证明机器历史上从未调过参数。
- R1 首次生成构建清单后，最后一条 git status 在产物目录执行报错。回到项目根目录已重新核实状态，构建、校验和清单不受影响。两端 47/47 项定向 CTest 通过，含自动下载 smoke、映射和回退测试。

~~~sh
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
cmake --build build --target cpnetflux_unit_tests cpnetflux cpnetflux-gridftp-server cpnetflux-tree-download-client -j 20
ctest --test-dir build -R 'TmpfsPagePipeline|ReceiveLocality|MappedFileWindow|MappedCollapse|automatic_download|ReceiveHandoff|TmpfsReceive' --output-on-failure
~~~

| 两端共同构建证据 | SHA-256 |
|---|---|
| RelWithDebInfo / Ninja 配置选项清单 | 098076dbae60d3d4d5f71566f1cc7eafbfdb16b95aa59c4607d0626bdedab93e |
| cpnetflux | fc4106f413eaab1ee29fa1b405812f317f9093858861b7249c1501881432ba5a |
| cpnetflux-gridftp-server | b6a465a2245f38149aa2331003eeab7342a663e0b7606b2b12f821bff8761901 |
| cpnetflux-tree-download-client | 3de6821e29a3f387589a981c1be02e6bc4b09f1c2d04958ccb3e6a928b5decc7 |
| build-info.json | ac6ad0895410091fc1ab5f896b5d61ce332a5bfb182ad192eebe7c34594146b0 |
| artifacts/61c034b41.id | a0409b19412102d880c4584e4838b13f89281b7fc0dcf6221bfbca6ce84d05cc |

### 原验收失败与混合路径的独立实验

D 为 R1 上 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality。以下从项目根目录运行，复现须用同提交与新批次名。服务程序是项目自身的 V3 服务端。没有运行外部 GridFTP 比较。两端显式使用 eno17095np0 的 192.168.100.1 与 192.168.100.2，明文 TCP，非原生 RDMA。MTU 1500，Ring RX/TX 1024，Combined 队列 R1 为 32、R2 为 63。普通 /dev/shm，挂载 rw,nosuid,nodev,inode64,usrquota。两组均开启 phase timing、CPNETFLUX_TMPFS_WINDOWS=1 与 CPNETFLUX_RECEIVER_PAGE_FAULT_PROFILE=1。诊断组额外设置大页变量，两组均不设置 PREPARE。没有配置应用限速。

~~~sh
D=/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality
export CPNETFLUX_RX_ARTIFACTS="$D/artifacts" CPNETFLUX_RX_VERSION=61c034b41 CPNETFLUX_RX_DIRECTION=both
CPNETFLUX_RX_RANDOM_SEED=20261222 python3 -Bu "$D/reproduce_folio.py" folio-6 one:1:auto,folio double:6:auto,folio
CPNETFLUX_RX_RANDOM_SEED=20261223 python3 -Bu "$D/reproduce_folio_mixed.py" folio-mixed-6 double:6:auto,folio
python3 "$D/analyze_folio.py" rx-folio-mixed-6
python3 "$D/analyze_folio_windows.py" rx-folio-mixed-6
~~~

1 GiB 双向各一对试传均通过独立 SHA-256。两台接收端各合并 512 页，内核 thp_collapse_alloc 同步增加 512。R2 接收轻微缺页由 263,444 降至 1,846，R1 由 263,477 降至 1,868。R1 接收大页试传的 rx_out_of_buffer 增加 2,354。单对数据不用于推断持续吞吐。

首批 16 GiB 全覆盖门未通过。R2 第一次合并成功 1,714 页，随后出现两次 ENOMEM，内核 thp_collapse_alloc_failed 增加 2。CP 报告 pass，但试验在独立目标 SHA 前被全覆盖断言中止，未纳入任何性能统计。网络快照一致、清理成功。原始 artifacts/rx-folio-6/double-1-0-folio.json SHA-256 为 c427aabe4e9fc72773b41ee60f05bb00facb0c9a2f8c02eca3967f5d15cc0dbd。

独立实验范围见 D/folio-mixed-scope.md。保留原程序、同一配置和同一服务逻辑，每方向六对，纳入所有完整传输。仅允许有记录的 ENOMEM 或 EAGAIN。逐笔校验成功合并与普通页旁路总字节、尝试次数、直收字节和文件摘要。R2 接收时两组均自动 handoff 16 GiB，间隔 4 MiB。单节点 R1 接收时两组均未 handoff。两方向不能视作同一硬件条件。吞吐按文件字节乘 8 除以整个 CP 下载命令墙钟计算，含页准备、校验和发布。独立验证时间另列，含复核时间为 CP 墙钟加目标整文件 SHA-256 墙钟，不含数据集生成、源端预先计算散列、采集和实验间等待。

### 16 GiB 混合路径结果

24 次下载全部通过。接收和发送两端各观察到每笔 16 个 TCP 关闭事件，包含控制与数据，应用报告 8 个数据连接，端点和路由一致。两端网络配置起止记录相同，未检测到换出或 OOM kill，接收进程 major faults 为零，两机清理收据均通过。明细见 [样本](../experiments/2026-12-18-receive-folio/samples.csv) 及 [分段对照](../experiments/2026-12-18-receive-folio/window_groups.csv)。

以下为每个方向每组 6 次的中位数。变化列为先算每对混合相对基线变化率，再取 6 个变化率中位数，与两列中位数之比有差别。

| 指标 | R1→R2 自动 | R1→R2 混合 | 逐对变化 | R2→R1 自动 | R2→R1 混合 | 逐对变化 |
|---|---:|---:|---:|---:|---:|---:|
| CP 文件吞吐 Gbps | 42.083 | 39.848 | −6.19% | 57.035 | 64.713 | +12.07% |
| CP 墙钟秒 | 3.266 | 3.449 | +6.60% | 2.410 | 2.124 | −10.76% |
| 含独立复核秒 | 14.737 | 14.818 | +1.03% | 13.491 | 13.111 | −2.73% |
| 接收进程 CPU 秒 | 23.366 | 27.761 | +15.73% | 17.338 | 14.849 | −14.47% |
| 轻微缺页万次 | 422.04 | 254.86 | −39.60% | 421.47 | 244.37 | −42.01% |
| 大页覆盖率 | 0 | 39.92% | — | 0 | 42.29% | — |
| 预备 CPU 秒 | 0 | 3.730 | — | 0 | 1.775 | — |
| 接收主机 softirq 秒 | 0.890 | 1.470 | +54.53% | 1.025 | 2.750 | +163.80% |
| 最快 250 ms 的接收 Gbps | 47.681 | 45.840 | −1.16% | 62.088 | 93.952 | +51.23% |

- R2 接收时仅 1/6 对更快，预备增加额外 CPU，接收 worker 本身 CPU 秒中位数 23.293 → 23.909。R1 接收时 6/6 对更快，lane CPU 秒中位数 17.299 → 13.092。整进程 CPU 已包含预备线程，softirq 为整机统计，二者可能重叠，不能相加。
- 6 对内每轮的先后由固定随机种子确定。R1→R2 有 5 对先跑大页，R2→R1 有 4 对先跑大页。样本顺序未完全平衡，内存碎片和端点状态随时间变化。没有通过清系统缓存、内存整理或重挂载制造大页。两方向的差异混有硬件、调度、软中断等因素，不能单凭结果归因为 NUMA。
- 成功合并次数与每笔接收机 thp_collapse_alloc 增量一致。两方向合计 41,464 次成功，45 次 ENOMEM，2 次 EAGAIN。R2→R1 第五对记录的 2 次 EAGAIN 没有对应的 thp_collapse_alloc_failed 增量，它们不能算作物理分配失败。其余 45 次与该计数增量吻合。全部 12 次大页试验都发生过回退。接收机 compact_stall 增量中位数 R2 从 0 到 7，R1 从 0 到 21。内核计数为系统级，只作交叉验证。
- 稳定性问题集中于 R1 接收。六次累计 rx_out_of_buffer 为 817 → 54,293，发送端 TCP 重传为 828 → 54,318 段，重传字节为 1,191,904 → 78,518,632。单次中位重传段为 3.5 → 8,454。R1 接收第三次大页条件 rx_discards_phy 增加 15，保留在统计中。R2 接收时六次累计 rx_out_of_buffer 为 534 → 0，发送端重传为 767 → 385 段。两方向接收端回程重传均为零。设备计数和 TCP 重传来自不同层，不推定逐包因果，也不能从 SHA 正确推断链路无损。
- 吞吐分段使用同一下载时钟的 50 ms 计数，按帧完成时刻记账。每次取最大连续五桶累计值作为 250 ms 峰值。R1 接收大页组为 93.35–94.21 Gbps，每次最长连续每桶达到 90 Gbps 的时间 400–600 ms，中位 450 ms。按每个顺序 range 的已合并前缀和计数重建，六次所有达到 90 Gbps 的桶共 33.646 GiB，全部位于合并前缀内。峰值受帧边界和桶相位影响，只代表短时应用进度。
- 对照每个相同文件偏移的 64 MiB 区间，排除每个 range 的首段，把跨回退边界的区间单列。先在每次传输内按区间类别取耗时中位数，再汇总逐对变化。R1 接收时大页覆盖的 602 段耗时下降 35.24%，回退的 797 段上升 2.55%。R2 接收时对应 536 段下降 0.33%，857 段上升 4.92%。两方向各六对的回退区间均变慢。覆盖区与回退区还对应传输的不同阶段，这一分析无法独立分离时间顺序、并发度或网卡压力。

### 额外内核采样

独立于上述 24 次运行，使用 D/folio-perf-scope.md 所述方案。只跟随下载进程及线程，perf record -F 499 -e cycles:pp -g，由 setpriv 在执行 CP 前恢复 Su 身份。按每个样本栈依次识别软中断或中断、大页合并或内存建议、缺页或 shmem、解除映射、复制、网络及其余。页缓存锁仅统计叶函数 native_queued_spin_lock_slowpath 且最近非锁调用者为 shmem_add_to_page_cache 的样本。锁统计与上述分类重叠，禁止相加。采样开销和调用栈深度会影响比例，不能把样本占比当作墙钟收益。

~~~sh
CPNETFLUX_RX_RANDOM_SEED=20261224 python3 -Bu "$D/reproduce_folio_mixed.py" perfcycles-folio double:1:auto,folio
python3 "$D/folio_profile.py" "$D/artifacts/rx-perfcycles-folio"
~~~

四次单独采样均通过独立 SHA-256 和网络及清理检查。每个方向只采一对，R2 接收的对照样本比正式批次慢，不能替代正式组或从中推算净加速。下表为 [接收进程周期样本](../experiments/2026-12-18-receive-folio/profiles.csv) 百分比。

| 接收端与条件 | 样本数 | 缺页或 shmem | 页缓存锁慢路径 | madvise 或合并 | 复制 | IRQ |
|---|---:|---:|---:|---:|---:|---:|
| R2 自动 | 14,534 | 76.92 | 14.42 | 0.01 | 15.65 | 0.44 |
| R2 混合 | 14,010 | 34.65 | 2.34 | 13.19 | 40.07 | 3.72 |
| R1 自动 | 8,786 | 77.32 | 14.10 | 0.00 | 12.11 | 2.04 |
| R1 混合 | 7,551 | 31.61 | 4.13 | 19.18 | 24.86 | 7.54 |

两次混合采样中，内存建议类别最常见的叶函数分别为 kernel_init_pages 和 collapse_file，R2 为 1,008 / 503 个样本，R1 为 680 / 493 个样本。复制相关的 _copy_to_iter 在 R2 为 4,844 个样本，在 R1 为 1,395 个样本。页缓存锁占比降低后，复制和内存初始化仍然昂贵。单对采样只能作为下一步的线索，未直接测量远端内存访问或证明某个锁主导当前所有样本。

### 结论与交接

大页路径保持默认关闭。16 GiB 未满足双方向收益或全量大页覆盖，反向的缓冲耗尽和重传也不适合默认启用。当前证据限于普通 tmpfs 上的诊断模式明文 V3 TCP，不能外推到磁盘持久化、其他文件系统、TLS 或生产就绪。

下一步先复用现有 TCP 与设备计数采集，在 50 ms 进度时间轴标注首次大页回退、接收窗口、重传、OOB 和两端 softirq。重点检验反向的重传发生在大页高速段还是切回普通页时。单独设计 R2 的复制开销对照，保持同一 handoff、位置策略和目标文件，在进程级采样中分开看准备线程和 readv 线程。只有确认瓶颈后再改变算法。新策略需用平衡 AB/BA 次序，关闭诊断重跑，并要求 CPU、总时间及网络健康同时通过。

### 证据归档

- R1 的 D/artifacts/rx-folio-mixed-6 保存 47 份 JSON 和 samples.csv。清单 [manifest.sha256](../experiments/2026-12-18-receive-folio/manifest.sha256) 的 SHA-256 为 7f6e6b524d6dcd3f1b9bf81cdb6142f6c4df6f80a0bd5f8480f6cc848dc64199。两端的 D/artifacts/rx-perfcycles-folio 保存各自接收的原始采样，R1 汇总。
- [双机运行脚本](../experiments/2026-12-18-receive-folio/reproduce_folio_mixed.py) 与 R1 原件相同，SHA-256 为 d7d36dfcbcf9ecbdda4bb644d901ede21655ba9cde9c6ea156e44c053c834fdf。初始失败批次脚本保留于 D/reproduce_folio.py，SHA-256 为 bd21b3a6dd7022a973ed57165c684459d9828454332c199dd96bd49cfc5fec82。
- 仓库分析脚本使用绝对路径复核。网络实验运行前需固定测试提交，恢复其两端一致的构建与清单，切勿用后续归档提交冒充实测版本。

~~~sh
E=docs/experiments/2026-12-18-receive-folio
A=/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/artifacts
(cd "$A/rx-folio-mixed-6" && sha256sum -c manifest.sha256)
python3 -B "$E/analyze_folio.py" "$A/rx-folio-mixed-6"
python3 -B "$E/analyze_folio_windows.py" "$A/rx-folio-mixed-6"
python3 -B "$E/folio_profile.py" "$A/rx-perfcycles-folio"
~~~

## 下一修复任务范围（分段检查点重复清单保存）

### 范围

修正 V3 分段文件接收中 recordVerifiedChunk 按清单间隔保存之后，分段检查点层对已保存内容再次执行原子清单替换的问题。分段检查点边界、100 ms 定时保存、EveryNChunks 策略、FinalOnly、提交和失败恢复语义保持明确且可测。新增只在仍有未保存校验块时写清单的显式接口，并由分段检查点拥有者调用。验证清单实际保存尝试数、完整校验记录和中断恢复内容。

### 非目标

- 不减少现有配置所要求的检查点频率，不改变默认值。
- 不合并不同传输、range、inode 的清单状态。
- 不改变文件数据刷新、CRC32C、校验记录、原子发布、最终提交或 resume 格式。
- 不重跑历史性能矩阵，不用源码核对替代实测保存计数。

### 验收标准

- 分段批量 1、清单 every_n_chunks 间隔 1 时，每个 1 MiB range 校验记录只触发一次检查点清单保存。
- 全局缺少未保存校验记录时分段刷新返回成功且不进行文件写入。
- 只有仍有 dirty 校验记录时，定时器、批次边界和异常退出路径都继续保存。
- TransferSession、DownloadSession、分段接收定向测试及相关 CTest 通过。
- R1 修改、测试、提交推送，然后 R2 快进同一提交并重建、运行相同门禁、核对构建配置与二进制摘要。

### 受影响文件

- include/cpnetflux/core/session/transfer_session.h
- src/core/session/transfer_session.cpp
- include/cpnetflux/core/session/download_session.h
- src/core/session/download_session.cpp
- src/core/io/persistent_tree_transfer.cpp
- tests/unit/transfer_session_test.cpp
- tests/unit/download_session_test.cpp
- tests/unit/persistent_data_session_test.cpp
- 本任务记录

## 分段检查点重复清单保存修复结果（2026-12-18）

实现提交前在 R1 完成。新增 TransferSession::flushManifestIfDirty() 和 DownloadSession::flushManifestIfDirty()。FileTransaction::flushRangeCheckpoint() 使用该接口，因此会话层刚因 EveryNChunks 间隔保存过校验记录时，分段检查点只清空待处理计数，不重复执行原子清单替换。仍有 dirty 校验记录时保持原有保存行为。显式 flushManifest()、提交和失败状态保存保持强制语义。

新增 PersistentTreeRangeTest.SingleRecordCheckpointDoesNotSaveManifestTwiceAtIntervalOne，分别覆盖上传会话和下载会话。批量 1、清单间隔 1、两个 4 字节校验块的场景中，检查点保存尝试从修复前的 7 次降为 5 次。5 次由初始清单、两个间隔触发保存和提交阶段的两个状态保存组成。文件内容、提交清单和最终验证均通过。

修改文件为：

- include/cpnetflux/core/session/transfer_session.h
- src/core/session/transfer_session.cpp
- include/cpnetflux/core/session/download_session.h
- src/core/session/download_session.cpp
- src/core/io/persistent_tree_transfer.cpp
- tests/unit/persistent_data_session_test.cpp
- 本任务记录

门禁命令：

~~~sh
cmake --build build --target cpnetflux_unit_tests cpnetflux cpnetflux-gridftp-server cpnetflux-tree-download-client -j 20
./build/cpnetflux_unit_tests --gtest_filter='PersistentTreeRangeTest.SingleRecordCheckpointDoesNotSaveManifestTwiceAtIntervalOne:TransferSessionTest.*:DownloadSessionTest.*'
ctest --test-dir build -R 'TmpfsPagePipeline|ReceiveLocality|MappedFileWindow|MappedCollapse|automatic_download|ReceiveHandoff|TmpfsReceive|PersistentDataSessionTest|PersistentTreeRangeTest|TransferSessionTest|DownloadSessionTest' --output-on-failure
~~~

R1 结果为定向测试 17/17、相关 CTest 76/76 全部通过。该修复没有重跑 16 GiB 网络性能矩阵，后续基线应同时报告 manifest_flush_interval_chunks、range_checkpoint_batch_chunks_effective 和 manifest_save.attempts。

### 修复提交与双端验收

- 修复提交：fa38a42a4fa8d61b126751aa0d415ee5d46411e8，GitHub 分支回读一致。
- R1、R2 均从该提交重新构建，源版本由 build-info.json 回读为同一 SHA。
- 两端构建清单 SHA-256：2016ea0f0584b32e08153ebf46a0f948908eda094cfce17da125d3a0d9dc3fb3。
- 两端 cpnetflux SHA-256：362201a7150bf3640974b3e1a9b9ea6b6690a9647bf8a5a63fe30b5ba18e397d。
- 两端 cpnetflux-gridftp-server SHA-256：0fdd4881a94d9255dfd54c174aad366ea08f768d6b02784fd93a5313d2a4e7eb。
- 两端 cpnetflux-tree-download-client SHA-256：d46d3f67815f588510c2b49535a1ccb9d3f8ee5f5639df01ab2e5a43b59e94ff。
- 两端 build-info.json SHA-256：285940603127b31a155efd5f8ea91210e9f4ce69735681eef39eb48306572ca6。
- R1 和 R2 的定向单元测试均为 17/17，相关 CTest 均为 76/76。默认网络性能矩阵尚未重跑。
