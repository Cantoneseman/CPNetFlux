# R770 R2 接收端定向 perf 剖析结果

本轮定位到前向 V3 新建 tmpfs 目标的首写缺页处理。已执行 256 MiB 本机对照和固定 RSS 的 5 GiB 双机剖析。现有软件候选缺少追回双向 40 Gbps 所需约 172 ms 的证据，判定为候选未准入。前向 35 Gbps 准入及双向 40 Gbps 正式矩阵尚未完成。

## 输入与采样范围

输入提交 `379d2db74d6a3f5739d7c84f6135db2d9e20d8f5`。定向 runner 提交 `bfee7360a7278d43e0858f5889adb66ef0a13a77`。第一次运行因启动器将相对命令名 `taskset` 交给 `execv` 而在 DATA 开始前退出，原目录保留。修复提交 `af1a74894775b0aa4bd495746d0077cd16415b44` 使用 `/usr/bin/taskset`，在独立目录完成一次有效负载剖析。双端在同一固定提交和 RelWithDebInfo 配置构建。

R2 普通用户的 perf 权限受限，`sudo -n perf stat` 可用。perf 只随本轮独占接收任务继承采样，V3 客户端和本机微基准以 Su（UID 1002）执行。核对了记录 PID、lane TID、样本 CPU 和程序符号。两端 `perf_event_paranoid=4`，验后 IRQ affinity 和数据网配置收据一致，网卡 RX/TX ring 读回均为 1024/1024。

## 256 MiB 本机对照

R2 在独占的 `/dev/shm` 路径上，以 4 worker 和 256 KiB 写入粒度执行现有 MappedFileWindow 微基准。两个臂冷阶段均首次写入新文件，每臂热阶段都写入同一数据量。keep 继续用存活映射，remap 重新映射同一驻留 inode。每臂一次定向采样，重复对照见[上一轮结果](2026-12-07-r770-rx-irq-overlap-01-result.md)。

| 计量 | keep | remap |
| --- | ---: | ---: |
| 冷首写累计 worker CPU | 186.857 ms | 186.178 ms |
| 冷首写 minor faults | 65,536 | 65,536 |
| 热写累计 worker CPU | 64.008 ms | 116.924 ms |
| 热写 minor faults | 0 | 65,536 |
| 冷与热两阶段累计 worker CPU | 250.865 ms | 303.102 ms |
| 微基准两阶段总墙钟，含校验与释放 | 98.643 ms | 111.531 ms |
| 微基准程序 cycles 样本 | 421 | 470 |
| 至少一帧未解析的微基准样本 | 398 | 446 |

两臂均通过两阶段数据校验，major faults 为零，回收临时文件。记录无显式 lost 事件，过滤启动器样本分别为 16/15。存在程序、libc 和内核符号。微基准深栈有较多无法展开的帧，因此用计时及 faults 对照支持驻留页重建映射有成本。保留同一映射使热阶段少约 53 ms 累计 CPU，相对于一次冷首写，额外准备再写仍多支付约 64 ms 累计 CPU。该累计量跨四个 worker，不能直接换算为整任务墙钟。

## 5 GiB 双机诊断与网络门

R1 从 `192.168.100.1` 向 R2 `192.168.100.2` 提供数据，R2 以 V3 download 收取。四路 TCP，DATA 256 KiB，`SO_RCVBUF` 每流请求 1 MiB、读回 2 MiB，每流 1.5 GB/s pacing，buffered inline mmap，CRC32C、1 MiB chunk、16-chunk checkpoint、tmpfs，关闭 TLS、压缩和持久化同步。

| Lane | R1 源端口 → R2 目的端口 | R2 RSS / incoming CPU | 数据阶段墙钟 | payload I/O 墙钟 | lane CPU | 物理 mmap 写 CPU |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| 0 | 61350 → 20048 | q2 / 4 | 1.258 s | 0.244 s | 1.130 s | 0.804 s |
| 1 | 61351 → 23297 | q3 / 6 | 1.261 s | 0.247 s | 1.145 s | 0.807 s |
| 2 | 61352 → 26399 | q4 / 8 | 1.254 s | 0.235 s | 1.116 s | 0.806 s |
| 3 | 61353 → 29580 | q5 / 10 | 1.268 s | 0.250 s | 1.129 s | 0.802 s |

每 lane 汇总两个范围。四条 lane 的 samples 都实际运行在 CPU 16/18/20/22 的应用 cpuset，可在这四核间迁移。四 lane 累计物理 mmap 写 CPU 3.219 s，mapped write 计得 1,310,722 次 minor faults。客户端进程共 1,329,694 次 minor faults、零 major fault、4.16 s system CPU、0.41 s user CPU，峰值 RSS 256,684 KiB。

应用摘要计时 1.2843 s，GNU time 显示 1.31 s，runner 诊断速率 32.786 Gbps。含包装器与采样写盘的外层操作为 2.254 s。V3 完成 1 个文件和 5,120 个验证 chunk，零恢复尝试，树哈希 `crc32c:e66db251`，独立 SHA-256 `867c60a763149bef989bd4f23ee180ee83022256ed1518841f6ee2e41b45f8c0`。中断恢复路径由既有 CTest 覆盖。

双端 NIC RX/TX 错误、OOB/missed 和 swap 增量为零。实验 socket 重传 R1/R2 为 5/0，重传 4,976/0 字节。R1/R2 全机 TCP 重传计数分别增加 7/1。正式网络门按归属到本轮连接的重传计数拒收。留存该样本用于 CPU 归因，正式速率仍以既有无错误、无实验 socket 重传的样本为准。

## cycles 调用栈与调度

共读取 4,841 个 cycles 样本，剔除 42 个启动器样本，另有客户端非 DATA 线程 44 个，表内为 DATA 的 4,755 个样本。无显式 lost 记录。89 个 DATA 样本至少含一处未解析帧，其中 14 个样本的栈叶未解析。13 个样本缺少项目帧，数量与前项可重叠。下表按 perf sample period 加权，代表已采集 cycles 的份额。墙钟区间与 CPU 数量取自应用或作用域内的切换记录。

| DATA lane 调用栈分类 | 样本 | 加权 cycles |
| --- | ---: | ---: |
| mmap 缺页中的 tmpfs folio 分配及插入路径 | 1,745 | 36.77% |
| mmap 缺页中的显式页清零栈 | 33 | 0.66% |
| mmap 缺页中明确识别的 PTE 建立栈 | 86 | 1.85% |
| mmap 缺页通用栈，细项不可归因 | 1,065 | 22.76% |
| socket receive，主要叶符号为 `_copy_to_iter` | 971 | 20.12% |
| 用户态映射 memcpy | 151 | 3.11% |
| 其他 mmap 内部工作 | 135 | 2.77% |
| 映射建立或释放 | 99 | 2.15% |
| checkpoint/commit | 123 | 2.63% |
| CRC | 103 | 2.18% |
| 任务上下文中观察到的硬中断 | 56 | 1.19% |
| 任务上下文中观察到的软中断 | 17 | 0.36% |
| 任务上下文中观察到的调度代码 | 11 | 0.24% |
| 未解析栈叶 | 14 | 0.29% |
| 其余已解析、未归属类别的复制和其他缺页 | 146 | 2.90% |

四类映射缺页合计 2,929 样本、62.05% cycles。通用缺页项中的 533 个样本停在 `asm_exc_page_fault`，还有 `__handle_mm_fault`、`fault_dirty_shared_page` 等通用帧。清零和可识别 PTE 分类只覆盖看到明确符号的样本，涉及内联、异常入口及共享路径的成本留在未细分项。用户态映射 memcpy 的 151 个样本全部识别为 `__memmove_avx512_unaligned_erms`。软中断数据的作用域限于实验任务上下文，RX 核上的独立 IRQ/softirq 工作由 watcher 收据记录。

在可配对的作用域内 OUT→IN 切换中，每条 lane 被抢占的离核运行间隙为 19.9–36.1 ms，其余间隙为 95.4–120.9 ms。后者包含等待接收等多种原因，切换记录本身无法细分。cycles 按每 lane 实测 CPU 粗换算，用户态映射 memcpy 约 30–41 ms，显式清零和 PTE 合计最高约 31 ms，识别到的 tmpfs 分配/插入约 397–424 ms。此换算依赖采样窗口及频率，供判断工作量级。

## 候选决策与现场复核依赖

上一轮零实验 socket 重传的前向 5 GiB 为 34.488 Gbps、1.24535 s。达 35 Gbps 需约 1.22713 s，差约 18.2 ms。达 40 Gbps 需约 1.07374 s，差约 171.6 ms。即使假设用户态映射复制的整段 lane CPU 都从临界路径消失，也只有约 41 ms。tmpfs 分配/插入单项则需消除或完全重叠约四成；其中新目标页的首次分配、映射与发布仍需完成。

历史诊断的整文件驻留准备花费 2.212 s，已驻留文件的 DATA 阶段仍有映射缺页，且必要准备成本应计入任务。本机同映射复用仅对重访有效，冷页预写后再写有效负载会增加一次写入。若用有界 helper 并行，必须操作真实事务映射、维护取消与恢复所有权，并在接收侧实际资源下隐藏至少约 172 ms 且覆盖带宽和 CPU 竞争。当前没有局部证据支持这项规模。既有 direct readv-to-mmap 在 1 GiB 五对 A/B 慢 36.7%，私有 tmpfs THP 在 1 GiB 两轮触发网络拒收，population/collapse 和 queued mmap 已有负结果。综合判断保留默认 buffered inline mmap，本阶段完成归因、停止候选开发。[历史诊断](2026-12-07-r770-large-file-headroom-01-result.md)

现场首先依赖可预约的 RX 隔离测量窗口。沿用相同四元组、RSS 队列、应用绑核、1024/1024 ring 和 5 GiB 四流口径，对时收集每队列 RX packets、R2 TX completion、IRQ/NET_RX 窗口、应用核调度、lane mmap 时序及实验 socket 重传。先复核固定配置下的前向 35 Gbps 和零 OOB/missed、零新增实验 socket 重传，再进入双向 40 Gbps 矩阵。另一方向约 48 Gbps raw TCP 的 OOB 用独立 8 秒窗口复核设备队列丢包和补给计数。若需要修改单项硬件参数验证因果，由管理员安排单变量对照及恢复读回。R2 定向 perf 权限本轮已实测可用。

## 复现、版本和证据

两端在运行前均构建 `af1a74894775b0aa4bd495746d0077cd16415b44`。R1 CTest 10/10，通过 mmap 成本、生命周期、下载配置、故障/恢复及 source-plan 门。runner 单测 38/38，Python 编译通过。三个运行时 SHA-256 双端一致，顺序为 server、download、upload。

```text
c2d6d82f5c8194a1ecff6434ab821cc5a70b70e32534d1b98e6da407d5241a26
a182e51f753ef7b4bfe2ba357573841cb0126d12dedcb5a4d9bbf959a05518d1
493390f8c868b106f240feadfde1f9044c4910f47b83842aa7e87be73e636f61
```

以下记录本轮命令。runner 的两个 run ID 已占用，复跑需在批准的测量窗口登记新 ID，并先复核同版本双端构建。R2 的本机采样使用已创建且独占的 tmpfs 路径，`revisit` 取 `keep` 或 `remap`。

```bash
cmake --build build -j 8
ctest --test-dir build --output-on-failure -R 'TcpSourcePortPlan|cpnetflux_source_port_plan_generator|cpnetflux_mapped_(cost_bench|lifecycle|download_config|download_fault)_smoke|cpnetflux_large_data_receive_buffer_resume_smoke'
python3 -B tools/perf/test_r770_annual_optimized_runner.py
sudo -n perf stat -e task-clock,cycles,minor-faults -- /usr/bin/true

sudo -n /usr/bin/perf record -e cycles -F 997 --call-graph dwarf,8192 \
  --sample-cpu -k MONOTONIC --switch-events --no-buildid-cache -o "$out/$revisit.data" \
  -- /usr/bin/setpriv --reuid "$(id -u)" --regid "$(id -g)" --init-groups --no-new-privs \
  -- /usr/bin/taskset -c 16,18,20,22 /usr/bin/sh -c 'id >&2; exec "$@"' sh \
  "$PWD/build/cpnetflux-mapped-cost-bench" --directory "$owned_tmpfs_dir" \
  --bytes 268435456 --workers 4 --frame-bytes 262144 --profile off --window-revisit "$revisit"

CPNETFLUX_FORWARD_RUN=2026-12-07-r770-rx-page-profile-01-retry \
  python3 -B tools/perf/run_r770_forward_path.py run af1a74894775b0aa4bd495746d0077cd16415b44

label=r1-avoid-perf-cold
sudo -n /usr/bin/perf script -i "$out/$label.perf.data" --ns --show-lost-events \
  -F comm,pid,tid,cpu,time,event,period,ip,sym,dso > "$out/$label.perf.stacks.txt"
python3 -B tools/perf/summarize_r770_scoped_perf.py "$out/$label.perf.stacks.txt" \
  --pid 3866338 --summary "$out/$label.summary.json"
```

双机证据在 `/home/Su/experiments/CPNetFlux/2026-12-07-r770-rx-page-profile-01-retry`。R1 的 `preflight.json`、`matching-builds.json`、`r1-avoid-perf-cold.json`、双端 watcher、`scoped-cycle-summary.json`、`postflight.json` 记录完整性、网络、CPU 与回收。R2 保存原始 `*.perf.data`、`*.perf.stacks.txt`、客户端 PID 及摘要，微基准文件在同根目录的 `2026-12-07-r770-rx-page-profile-local`。首次启动失败留在 `2026-12-07-r770-rx-page-profile-01`，两端收据均通过清理。实际诊断后两端 payload、临时凭据及实验 listener 均回收，生产 2121 PID 仍为 2591/7437。R1 两份历史未跟踪 worker-state 文件保留。
