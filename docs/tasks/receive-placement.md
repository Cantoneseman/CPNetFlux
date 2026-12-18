# CPNetFlux 接收局部性、普通页切换与调度信号

输入 f8b8ffe127261e64b3bb46c1358ecae0e619538f，依据[上一轮](../experiments/tcp-cost/README.md)。R770-1 单人开发，R770-2 仅同步已推送的明确提交。

## 范围和验收

1. 优先隔离接收工作线程位置。仅对显式试验的全新 V3 明文 TCP tmpfs 接收，从已连接 socket 的本地 IPv4 查唯一接口及设备节点。仅选择已有空闲线程，无合适线程或提示无效回原池，连续位置不匹配停用。保持交接间隔、页首选、分段、检查点、传输格式及控制组不变。单节点继续原直收。
2. 另做普通页受控切换。按各租约相同绝对偏移停止主动合并，采用相同 256 KiB 粒度比较同步触页和仅提前一块的有界准备。模拟边界与真实拒绝分列。不提前领取工作、认证或发布。按先前两个版本的已确认字节和长段耗时回看第二份租约，调度信号先只读验证。
3. 非目标为更改默认自动路径、CPU 亲和、端口/RSS、系统网络和大页策略、挂载、速率、TLS、verbs、Beta、校验与断点语义。沿用现场配置，不能保证无历史调优。
4. 影响 receive_handoff.h、接收位置辅助函数、persistent_tree_transfer 头与实现、mapped_file_window 头与实现、mapped_file_window_test.cpp、receive-sustain/run.py、receive-25gb 的 audit25.py 与 resume25.py、receive-placement 证据与本任务。扩充 BACS 空闲检查以涵盖本轮 transfer.py / wire.py。原始证据放在 R1 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/{artifacts,rx-placement,sustain}。
5. CMake 与定向 CTest 覆盖提示缺失、空闲选择、迁移停止、边界和失败、CRC 和恢复。两端同提交、配置和 SHA 核实后，BACS 与链路空闲才开始。普通 /dev/shm，25,000,000,000 字节、8 通道、V3 明文 TCP、直连地址显式绑定、CRC32C 与独立 SHA-256。双向诊断，关闭剖析做双向平衡配对，报告逐轮与中位、资源成本、重传和缓冲耗尽，不提升未通过验收的开关。

R1 开发测试通过 60/60，ctest --test-dir build -j 1 -R 'ReceiveLocality|TmpfsPagePipeline|MappedFileWindow|MappedCollapse'。旧 tcp-cost 的 20 个样本重算后所有非 perf CSV 逐字节一致。本次新增普通页计数位于 tmpfs_receive_pipeline.h。两种开关隔离，R1 单节点 device 为负对照。正式主比较为 R2 原方案与网卡节点提示，R1 同粒度普通页同步与提前一帧。另按诊断决定是否扩展 R2 普通页正式对照。

## 阶段结果

开发提交 21b8ab427b19b9cebec883dd5d997b17ff290907 已推送并回读同一远端 SHA。[报告和复算命令](../experiments/receive-placement/README.md)归档 24 次正式、12 次诊断以及单独列示的中断批次。双端 335/335 项定向 CTest 通过，20 个 CSV 在 R1 重算并逐字节核验。对端保留实测代码提交，本轮归档不改运行代码。

- R2 设备提示正式中位 71.97 → 70.69 Gbps，逐对变化中位 −4.53%。三次提示诊断只有一次改变了池首选，涉及 6.18 GiB。R1 负对照未走工作池。
- 固定尾段普通页时，提前一帧相对同步的中位吞吐为 R1 78.35 → 62.72、R2 52.71 → 50.39 Gbps。八对接收 CPU 全增。按进程核算，轻缺页并未随接收线程指标大幅下降。
- 12 次诊断，提前 ACK 与长段耗时的排序分别命中 9/24 与 16/24。暂不接入在线调度。新开关默认关闭。普通 V3 中断恢复跳过字节、尾帧与全文件 hash 均通过。
- 下一轮优先减少同文件普通页首次写入成本，在相同切点下比较同步提示与按需触页，再单因素收紧并发。R2 分层记录空闲工作线程位置、接收执行字节与重传。保留自然大页对照、CPU 和网络健康退出条件。
