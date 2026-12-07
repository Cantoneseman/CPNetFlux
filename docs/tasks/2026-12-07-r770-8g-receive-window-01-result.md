# R770 8 GiB 明文接收窗口 A/B 结果

**拒收 2 MiB 请求。8 GiB 双向 40 Gbps 仍未通过。** 输入为 15cb89f75d3c3e622d90adc6efcc0b5c0448d6b7。试验固定提交为 3038cccf14b66e278fdf9c76e00fc785d03cf9fd，R1、R2 和 GitHub 分支在发载前核对一致。本结果提交撤回试验引入的运行时和 runner 功能，试验提交供复现。

[任务范围和预设验收门](2026-12-07-r770-8g-receive-window-01.md)。网卡本地 NUMA 上只有一个 LLC，无法构造 NUMA 不变的 LLC 分散臂。四条 TCP 流、四独立物理核、IRQ/SMT 避让、RSS q2–q5、1024/1024 RX/TX ring、256 KiB DATA、1.5 GB/s 每流应用限速、2 GB/s 每流 socket 平滑、CRC32C、1 MiB chunk、每 16 块 checkpoint、冷事务私有 tmpfs。正式计时包括挂载和任务结束，独立 SHA 和清理另计。控制与试验四条接收 DATA socket 的请求分别为 1/2 MiB，逐流回读分别为 2/4 MiB。全部使用轻量计时。

| 方向 | 顺序 | 请求 | 整任务 Gbps | 时间 s | 网络与完整性判定 |
| --- | ---: | ---: | ---: | ---: | --- |
| R1→R2 | 1 | 1 MiB | 38.584 | 1.781037 | 零网络错误，低于 40 |
| R1→R2 | 2 | 2 MiB | 37.145 | 1.850032 | 零网络错误，低于 40 |
| R1→R2 | 3 | 2 MiB | 37.379 | 1.838438 | 零网络错误，低于 40 |
| R1→R2 | 4 | 1 MiB | 38.430 | 1.788192 | 零网络错误，低于 40 |
| R2→R1 | 1 | 1 MiB | 40.042 | 1.716187 | 零网络错误，单次达 40 |
| R2→R1 | 2 | 2 MiB | 41.214 | 1.667381 | 拒收，R1 RX missed/OOB 各 +29，DATA 重传 +29 |
| R2→R1 | 3 | 2 MiB | 41.590 | 1.652290 | 拒收，R1 RX missed/OOB 各 +33，DATA 重传 +33 |
| R2→R1 | 4 | 1 MiB | 39.714 | 1.730368 | 零网络错误，低于 40 |

八份均完成 V3、8192 个 verified chunks 和独立 SHA-256，双端 swapout 和接收进程 major faults 为零。两端发载前无直连连接，计数稳定。运行均命中计划的四个 RX 队列和 IRQ 主核，部分连接复用端口时使用备选绑定，收据保留实际四元组。每份私有挂载、服务和目标均清理，postflight 确认双端源、载荷、凭据、本轮监听均已回收，原有端点身份一致。

- 前向两对候选分别慢 69.0 / 50.2 ms。中位吞吐 38.507 → 37.262 Gbps（约 −3.2%），接收进程 CPU 0.686 → 0.760 s/GiB（约 +10.7%）。对照四流终态窗口受限 111–159 ms，候选 173–254 ms。约百毫秒一次的观测中，逐流广告窗口中位数约 0.8–1.3 MiB。2 MiB 请求下窗口仍最低约 22 KiB，候选两份任务共 88/96 个逐流采样点有待发数据。R2 未观测到持续更大的广告窗口；现有采样无法分离短 ACK 间隔、窗口更新、映射写和调度。40 Gbps 需 1.718 s，本轮原配置中位差 66.6 ms，历史最佳正式干净样本差 28.5 ms。
- 反向两份候选窗口受限 0–8 ms，对照 23–53 ms；逐流广告窗口中位约 2.7–2.9 MiB，对照约 1.2–1.4 MiB。拒收分别落在 DATA 61351→23237（R1 q3，41,992 B 重传）和 61352→26439（R1 q4，47,784 B 重传）。第一份在 ACK 1.793→2.009 GB 的约 149 ms 区间内增加 29 次，第二份只在 socket 终态定位到 33 次。设备计数与逐连接重传吻合，现有数据无法证明扩大窗口引发丢包。两份候选速率均排除出合格成绩。
- 停止放大缓冲。若继续 8 GiB，前向在原 1 MiB 条件下按 lane 缩短观测间隔，对齐第二个 1 GiB range 的接收等待、映射写、线程调度和广告窗口下探，寻找能解释约 30–67 ms 的机制。反向需要对齐 R1 q3/q4 短窗 NAPI/RX 和发送 socket 事件。正式样本沿用零错误门。

既有明文 5 GiB 双向验收、8 GiB 恢复、四流 TLS 与广州部署边界继续引用[前序结果](2026-12-07-r770-steady-tls-followup-result.md)及[现场验收](../release/100G_FIELD_ACCEPTANCE.md)。

## 复现与证据

候选和对照使用同一 RelWithDebInfo/Ninja 构建，两端均启用 TLS、RDMA 编译能力，实际使用 TCP。试验版本两端三个二进制 SHA-256 顺序为 server、download、upload。

    8ee7a9afbe757c6614e8ce4a456ff0ba203210b41a38fa773505a1af7573d92a
    913ba00e7238ac5396792304af3a88ee7d1bc3671ba1c042c8bb976d6b7f20c5
    e3576d7ad3184001b7b80eff40d0a914e0050cd2ce84575c6e1c97bd932018d6

    cd /home/Su/projects/CPNetFlux
    cmake --build build --parallel 4 --target cpnetflux-gridftp-server cpnetflux-tree-download-client cpnetflux-tree-upload-client cpnetflux_unit_tests
    ctest --test-dir build --output-on-failure -R 'PersistentSessionTest|KernelPacing|SenderPac|tls_large_data_comfort'
    python3 -B tools/perf/test_r770_annual_optimized_runner.py
    bash -n tools/perf/run_r770_cold_thp_receiver.sh
    CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tail-window-ab \
        python3 -B tools/perf/run_r770_cold_thp.py run 3038cccf14b66e278fdf9c76e00fc785d03cf9fd

候选相关 CTest R1 64/64、R2 63/63（两侧注册数量不同），R1 Python 39/39，shell 语法与阶段门正负分支通过。无副作用参数检查模拟尚未创建的目标槽位，实跑通过 runner 原生目录检查。原始证据在双端 /home/Su/experiments/CPNetFlux/2026-12-07-r770-cold-thp-admission-01-tail-window-ab。R1 集中存放 matching-builds.json、isolation.json、两份 RSS 计划、八份样本和 acceptance、逐 socket watcher 和 postflight.json，stage_pass=false、launch_error=null，全部清理通过。
