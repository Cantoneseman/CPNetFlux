# TCP 单文件分配与持续接收
输入 577ad0f88c9c2bad523b267b52c3603626a38cd5。初版脚本只测连续区、另一次固定布局与顺序混杂，均不纳入。R1 单写，双端同步明确提交。实验放在 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality 下 partition 与 artifacts。
1. 扩展 receive-first-touch/inode_layout_probe.cpp、audit_inode_layout.py，8 线程 2 GiB 同一页策略，连续、交错、按线程节点分区及独立临时文件完整合并，平衡配对，分开核算 CPU、缺页、栈和内存计数。再验证同文件映射内的准备顺序，不改变已授租约。
2. 针对 receive-sustain/run.py、tcp-partition、core/io、storage、测试和相关报告，区分普通映射、预建映射和匿名目标，独立核算读取、CRC、准备、状态与内存流量。结合证据决定读取实验。
3. 有界混合与未领取租约离线预测、平衡验收。全部默认为关。保留 V3、检查点、恢复、Beta 和原有配置，不绑核、限速或改系统网络、大页与挂载。两机同版本同构建指纹、定向 CTest，BACS 结束和直连空闲后 25 GB 普通 tmpfs、8 路明文 TCP，显式绑定直连，CRC32C 与独立 SHA。计入所有文件准备和发布，独立复读单列。记录每轮供给、合并及网络健康。沿用现场设置不能排除历史调优。

### 实现界限

初测只保留 68aeaa5 上两端匹配的 layout 与逐线程数据及单独采样。更正早期口头说明，正式布局为 block、2 MiB interleave、按 getcpu 排序的 local 及 merge，256 KiB 是每次写入粒度。内存基准首批 8 GiB 未在启动前核对 bench SHA，不入选。扩展 tools/perf/cpnetflux_v3_memory_bench.cpp 和 tools/test/run_cpnetflux_v3_memory.py 及实验审计脚本。CP 内只允许当前活跃映射和租约内的同步提示顺序变化，每次最多 32 MiB，另外独立比较普通页 2 个许可；不提前确认、不跨租约，保留短帧。对 80% 软件切点与自然供应分别报告。正式组可采每租约结束一次的页数字节，关闭 CPU、时间轴和栈采样。

68aeaa5cc44ed24d5eeaa27f3667fccaf962af51 已推送并回读。探针两端 SHA cc76a50982f67b65bbe9fc37b8173ec2cf6f51eb272f66e0a1b537339c7c3b3d。两端 2 GiB 同步准备组，计入完整合并的配对时间 R1 +129.06%，R2 +109.31%。停止拆分文件，继续验证单文件映射内顺序及并发。R1 68 项定向测试通过，新增租约界限和匿名、映射热冷对照，命令 ctest --test-dir build -j1 -R 'ReceiveLocality|TmpfsPagePipeline|MappedFileWindow|MappedCollapse|cpnetflux_v3_memory_smoke'。
