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
