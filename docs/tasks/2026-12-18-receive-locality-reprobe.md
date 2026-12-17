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
EOF
cd /home/Su/projects/CPNetFlux && git add docs/tasks/2026-12-18-receive-locality-reprobe.md && git commit -m "Define bounded receive locality reprobe phase" && git push origin HEAD && git ls-remote origin refs/heads/codex/V3-GRIDFTP-OPTIMIZED-RERUN-01
