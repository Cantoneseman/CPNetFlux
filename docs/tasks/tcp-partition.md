# TCP 单文件分配与持续接收
输入 577ad0f88c9c2bad523b267b52c3603626a38cd5。初版脚本只测连续区、另一次固定布局与顺序混杂，均不纳入。R1 单写，双端同步明确提交。实验放在 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality 下 partition 与 artifacts。
1. 扩展 receive-first-touch/inode_layout_probe.cpp、audit_inode_layout.py，8 线程 2 GiB 同一页策略，连续、交错、按线程节点分区及独立临时文件完整合并，平衡配对，分开核算 CPU、缺页、栈和内存计数。再验证同文件映射内的准备顺序，不改变已授租约。
2. 针对 receive-sustain/run.py、tcp-partition、core/io、storage、测试和相关报告，区分普通映射、预建映射和匿名目标，独立核算读取、CRC、准备、状态与内存流量。结合证据决定读取实验。
3. 有界混合与未领取租约离线预测、平衡验收。全部默认为关。保留 V3、检查点、恢复、Beta 和原有配置，不绑核、限速或改系统网络、大页与挂载。两机同版本同构建指纹、定向 CTest，BACS 结束和直连空闲后 25 GB 普通 tmpfs、8 路明文 TCP，显式绑定直连，CRC32C 与独立 SHA。计入所有文件准备和发布，独立复读单列。记录每轮供给、合并及网络健康。沿用现场设置不能排除历史调优。

### 实现界限

初测只保留 68aeaa5 上两端匹配的 layout 与逐线程数据及单独采样。更正早期口头说明，正式布局为 block、2 MiB interleave、按 getcpu 排序的 local 及 merge，256 KiB 是每次写入粒度。内存基准首批 8 GiB 未在启动前核对 bench SHA，不入选。扩展 tools/perf/cpnetflux_v3_memory_bench.cpp 和 tools/test/run_cpnetflux_v3_memory.py 及实验审计脚本。CP 内只允许当前活跃映射和租约内的同步提示顺序变化，每次最多 32 MiB，另外独立比较普通页 2 个许可；不提前确认、不跨租约，保留短帧。对 80% 软件切点与自然供应分别报告。正式组可采每租约结束一次的页数字节，关闭 CPU、时间轴和栈采样。

68aeaa5cc44ed24d5eeaa27f3667fccaf962af51 已推送并回读。探针两端 SHA cc76a50982f67b65bbe9fc37b8173ec2cf6f51eb272f66e0a1b537339c7c3b3d。两端 2 GiB 同步准备组，计入完整合并的配对时间 R1 +129.06%，R2 +109.31%。停止拆分文件，继续验证单文件映射内顺序及并发。R1 68 项定向测试通过，新增租约界限和匿名、映射热冷对照，命令 ctest --test-dir build -j1 -R 'ReceiveLocality|TmpfsPagePipeline|MappedFileWindow|MappedCollapse|cpnetflux_v3_memory_smoke'。

### TCP 接收与租约实验计划

在 8cbab2514dfcef904351e9407ebe7d440e5cff48 双向独立 SHA 验证的基础上，比较仅消费线程位置、仅短读合并、仅准备控制、三者组合、仅发送侧交付信号，以及同版 auto 和原候选。实现涉及 tmpfs_receive_pipeline、mapped_file_window、persistent_tree_transfer、dynamic_file_queue、control_server、两项单元测试及 receive-sustain/run.py、receive-25gb/resume25.py、tcp-partition。默认关闭。不依赖主机名。检测不到计数时保留可用局部信号。发送端观测 ACK、重传和窗口限制，接收端读取积压、乱序、接收窗口、内存及 OOB，双方不增加协议字段。只允许未发出的租约调换位置，不能干预恢复、校验、重试和取消。加入 transient / hard failure、短尾、错误租约、无证据不改序等门禁。关闭跟踪的双向各四对，每对都在本轮同一版本完成，按端到端和网络健康决定是否保留。负结果不提升到默认。

R1 139/139 定向通过。首次编译发现新成员和既有 pressure_ 同名，改名。首次租约测试发现 25 GB 对齐后的第 10 段比第 9 段短 2 MiB，提前触发了按长度选择，试改领取顺序也未解决。保留 8 个真实首租约的测试和旧算法，只为新 delivery 增加范围类别门槛。补采两端 NUMA 提示缺页、迁移及 tools/perf/cpnetflux_v3_memory_bench.cpp 数据段计数。取消时仍排空映射借用。下一步两端同版扩大门禁、断点恢复、诊断及四轮正反序。

### 每节点余量保护

e21bf65e66b008cd9276ed1ad8bec817bc99bb17 已推送并回读，两端 347/347，同一构建指纹。R1 25 GB 中断后按 V3 跳过 12288 块并完整校验。diag-blend 与 bare-blend 双向完成。R2 place 有 3/4 次节点 1 在接收后无剩余 2 MiB 单元，原候选四次都全覆盖。R1 组合每轮 OOB 高，继续关闭。针对 tmpfs_receive_pipeline、mapped_file_window、persistent_tree_transfer、mapped_file_window_test、receive-sustain/run.py、tcp-partition 增加一个默认关闭的双节点分配预算，单机不改变手工配置。只改变未来准备工作的偏好，不迁移页或工作租约。双节点 25 GB 一轮诊断、四轮反序配对，同版原候选与 place、reserve。单节点无可用条带预算，保留上组单节点验收，不重复无效处理。CPU、吞吐与网络健康联合判定。

### 交接

9d243cfdaad71cc06986335c689c10c0d9d554a4 代码已推送并回读，R1 140/140 定向通过，两端 348/348。预算保护相对无保护偏好配对差中位 +18.29 Gbps，相对原条带 −2.60 Gbps。保留双节点原条带和单节点原候选作为研究对照，所有新增项默认关闭。详细结论、构建和复算命令见 [实验记录](../experiments/tcp-partition/README.md)。后续先保持落点均衡并单独评估消费位置，对照首秒网络压力和 NUMA 迁移，不把跨批次差值当作净收益。最终只含证据的提交以 git log -1 -- docs/experiments/tcp-partition/reserve 为准，双机已验收的程序版本为上列代码提交。

复核从原始记录独立重建 26 + 63 + 15 条文件样本，逐轮已有字段、配对、链路、时间段、布局统计、复制和补采 NUMA 表均与归档一致。R1 和 R2 实验临时文件清理已核实，R2 保留已验收代码提交，下次互传前需按届时明确版本重建两机。
