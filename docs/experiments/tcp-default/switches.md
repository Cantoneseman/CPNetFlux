# 阶段 3.1 · TCP 下载开关处置

输入 6551f86fa。表中大写短名省去 CPNETFLUX_EXPERIMENTAL_，带 CPNETFLUX_ 的为全名。均缺省未设置。处置描述能否由产品自动选择对应行为。为复现历史保留原解析器和互斥报错，退出项不进入自动选择。复跑老版本用冻结提交和 [原命令](../tcp-freeze/reproduce.md)，不要把旧环境带入标准组。

|端与开关|原有行为和必要条件|处置|
|---|---|---|
|客户端 cpnetflux download|默认按可用逻辑 CPU/2 限 1～8 路。手工指定连接、数据面、TLS、校验、落盘或调度取消自动配置。保留 V3 鉴权、校验与恢复。独立旧 CLI 和库不擅自加入|条件默认|
|客户端自动 handoff、TMPFS_WRITE|无覆盖、新单文件、单链路、8 通道、8～16 GiB 含两端、可选 NUMA 节点和可用工作池才交接。直写还要求已打开的普通 tmpfs 文件、POSIX direct、CRC32C、未启用竞争写策略。大页加帧提示才将上界扩到 32 GiB。显式 off 也阻止自动交接。worker、pool、inline、queue、pwrite 上限 8 GiB，handoff、handoff_copy 上限 16 GiB|原自动交接条件默认，显式试验暂时保留|
|客户端 HANDOFF_INTERVAL_MIB、HANDOFF_REPROBE_MIB|交接默认 4 MiB，显式 4/16/64。重探默认 0，显式 64/256 与 stripe、split、RX_TRIAL 冲突|暂时保留|
|服务端 CPNETFLUX_TCP_RANGES_PER_CHANNEL、TCP_TAIL|原每路两段，显式 2～16 排斥 taper。taper/service 的 32 段要求单文件 8 路、1 MiB 块、256 KiB 帧、新传、无压缩、非托管明文 TCP CRC32C。8～16 GiB 每 256 MiB 整点或 17～32 GiB。service 还需窗口 2。服务端按权重 10/4/1 生成 8/8/16 个连续租约，最后一段吃余数|service、taper、forecast、delivery 退出产品路径，手工分段暂时保留|
|服务端 SERVICE_TRACE|随调度观测，snapshot 采交付数据|仅供诊断|
|客户端 PACKED_CHECKPOINT、RANGE_CHECKPOINT_ENCODING_CACHE|CRC32C、1 MiB 块，自动缓存从 512 MiB 起，批次大于 1。packed=1 仅新传 8～32 GiB。后者仅旧 8 GiB 实验 mmap。分组只改编码缓存，不改磁盘格式、清单间隔 16 或分段批次 256|packed 退出产品路径，后者仅供诊断|
|客户端 TMPFS_FRAME、TMPFS_LARGE_FOLIO、RX_TRIAL|populate 只在新传自动明文直写，排斥另设页面准备。2 MiB 对齐，inline2m 同步，stripe2m 按偏移交替节点，overlap6 每路提前一块，全文件至多 6 个建页许可。失败回到普通页直接读取。旧 collapse2m 异步、split2m 以及 match/range、wait、retry、pressure、flow、batch、bridge、overlap 等其余试验保留复现|全部退出产品路径，保留显式复现|
|客户端 CPNETFLUX_TMPFS_PREPARE、TMPFS_GUARD_SCOPE、CPNETFLUX_RECEIVE_LOCALITY|缺省无准备或放置提示。off、1..8、inline1..8、probe、local、local_adaptive、adaptive、handoff_adaptive，range 仅后者。显式 group/first/off 禁用自动交接|暂时保留，遵从显式配置|
|客户端 RX_LOOKAHEAD、RX_DEVICE、RX_TAIL、RX_INGRESS、RX_ORDINARY_GROUP、RX_BLEND、RX_CONSUMER、RX_DRAIN、RX_BUDGET|均依赖实验路径。位置和普通页组要求 overlap6+stripe，尾段有 80% 软件切点，budget 依赖 consumer+stripe，合读排斥精确读统计和等待策略。无稳定净收益或有物理丢弃|退出产品路径|
|客户端 DOWNLOAD_WRITE、DIRECT_MMAP_RECEIVE|显式旧 mmap 有连接、缓冲、直接写入限制，自动入口不强开。直接映射与帧预备不兼容|暂时保留|
|客户端 RX_COUNTS，CPNETFLUX_TMPFS_WINDOWS，CPNETFLUX_RECEIVER_CPU_PROFILE、CPNETFLUX_RECEIVER_PAGE_FAULT_PROFILE 等观测|记录范围、时间与 CPU，正式默认组全部清除|仅供诊断|
|发送端 SENDER_PHASE、SENDER_LATE_PROFILE、SENDER_PACING_SCOPE、SENDER_TIMER_COMPENSATION|旧限速实验子项，依赖显式 pacing 路线。不设应用或内核限速|退出产品路径|
|客户端 CPNETFLUX_RANGE_CHECKPOINT_BATCH、CPNETFLUX_RANGE_DIRECT_WRITE、CPNETFLUX_RANGE_WRITE_BATCH_BYTES、CPNETFLUX_RECEIVER_PAYLOAD_EXECUTION、CPNETFLUX_STAGE_WRITE_CONCURRENCY 等|显式配置优先于本次新策略，沿用已有解析。自动配置已指定的范围批次优先于旧环境变量|暂时保留|

3.5 复核后本表给出最终处置。两组候选曾接入条件默认，验收未通过，自动入口已移除。下载参数 --tcp-download-policy auto（默认）与 compatible 在本版采用相同的旧策略。compatible 在两版评估提交中关闭新协商，不清除显式实验配置。验证标准命令须同时清理两个进程的实验环境。

核对入口为 src/config/tree_transfer_options.cpp、src/apps/download_cli.cpp、src/core/io/tree_transfer_client.cpp、persistent_tree_transfer.cpp、include/cpnetflux/core/io/receive_handoff.h、tapered_ranges.h 和 src/protocol/control/control_server.cpp。原实验设置一端不会隐式配置另一端。详情以各值的解析和校验为准。
