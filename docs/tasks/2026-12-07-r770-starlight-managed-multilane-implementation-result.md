# 星光受管四流本机交付与 R770 双机预检

输入 `372b331c5bb2ff2cfa6983f37d25cfff93d04482`。四流实现 `96b4aafbda6807ea48017d043941f288b5aa61d8` 已推送并回读，R1、R2 同该提交构建配置及三个二进制一致。受管站点服务与星光部署默认单流。四流需要对端 `start-v3 --site-lanes 4` 和发起端站点命令或星光部署配置显式启用。

## 本机验收

- 四流站点 CLI 真实 mTLS 上传与下载，各传输 8 个文件，逐文件核对 SHA-256、四条 DATA 连接和成功终态。默认服务拒收四流请求，原默认单流、站点身份重签、授权撤销和覆盖策略回归通过。
- 回环 mTLS 下载在有效 DATA 开始后终止一条独立数据连接。复用通用恢复路径，四条初次连接加一次重连，逐文件 SHA-256 一致，摘要记录一次 lane-local recovery 与一次恢复额度消费。中断用例覆盖下载方向。
- 批次按站点 SPKI、操作、授权别名与 batch ID 分隔，后续 lane 比较授权版本、目录路径和 inode、覆盖策略及动态批次配置。检查作用于加入、目录创建、上传发布和 DRAIN。失败 lane 保留所有权至原处理线程释放，局部回归验证释放后重新加入。现场仍需遵守受控挂载和目录权限约定。
- 星光部署选择四流时，正常退出的 V3 worker 还必须交付四个不同 channel 的成功摘要。独立回归证明缺少 lane 证据则任务失败。站点 workflow、站点绑定和星光适配器各三次通过，总计 22 项相关 CTest 与 39 项 Python runner 门禁通过。

## 双机前向与四流 TLS

- 18:20:05 连续预检发现 Beta 的 TCP 41621，两项均中止于发载前。18:35:22 至 18:35:30 连续四次采样未见数据增量，已实际调用前向 runner，内置资源门报 `R2 host full memory PSI` 并在创建服务前退出。18:35:38 TLS 的独立窗口发现同一套服务的直连流量。18:37 复测再次记录 41621 和 41800–41803 流量。
- 18:36:04–18:36:15 的 6 次复核中，R1 RX 增加 1,652,875,586 B，R2 TX 增加 1,650,351,587 B。采样为管理平面轮询，时点略有偏移。Beta 后续进入 `holdout`，18:37:50 实际 PID `910686` 仍在运行。保留 1024/1024、原生产 2121 和共享 `/dev/shm`。本轮无正式跨机吞吐样本，前向 35 Gbps、独立四流 TLS 30 Gbps、双向 40 Gbps 和 8 GiB 验收待直连及资源检测通过。

原始证据在 R1 `/home/Su/experiments/CPNetFlux/2026-12-07-r770-cold-thp-continuation-02`。`managed-build-r1.json` 与 `managed-build-r2.json` 逐字节一致。`window-*.log`、`resume-launch-1796639730.log` 和 `window-final-1796639764.log` 保留预检拒收。`site-four-lanes-red.log` 记录初始 CLI 未支持四流，`site-four-lanes-green.log` 记录首版测试误复用旧源清单的拒绝，改用独立源树后复测通过，最终文件为 `site-managed-local-acceptance.log` 和 `site-managed-final-repeat.log`。

```bash
cmake --build build --parallel 4 --target cpnetflux-gridftp-server cpnetflux-tree-download-client cpnetflux-tree-upload-client cpnetflux_unit_tests
ctest --test-dir build --output-on-failure -R '^PersistentDirectoryBatchTest\.|^cpnetflux_(site_.*|starlight_adapter|gridftp_control_mtls_smoke|tls_large_data_comfort_smoke|lane_recovery_smoke)$'
ctest --test-dir build --output-on-failure --repeat until-fail:3 -R '^cpnetflux_(site_binding|site_agent_workflow|starlight_adapter)$'
python3 -B tools/perf/test_r770_annual_optimized_runner.py
```

## 直连释放后的 5 GiB 实测

Beta 的 holdout 完成 320 条记录，anchors 完成 48 条，随后 ancillary 继续使用直连。跟踪实际进程至退出，18:49:53 观察到链路释放，双端四次空载字节、端口、构建及 runner 内置预检通过。前向运行时提交为 `9c252d6d657bc5aa6d457a328517d36c85c0f165`。两端 RX/TX ring 1024/1024，显式绑定 192.168.100.1/2。两臂实际 RSS 为 q2–q5，R2 应用核 16/18/20/22，RX IRQ 核 4/6/8/10。每个目标为新事务文件，整任务墙钟纳入私有挂载及准备开销，独立 SHA-256 另计。

| R1 → R2 5 GiB | 墙钟 | 诊断 Gbps | 接收 CPU 秒/GiB | 接收 minor faults | 实验 socket 重传 | R2 RX missed / OOB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `huge=never` | 1.3785 s | 31.16 | 0.8813 | 1,328,441 | 11 | 0 / 0 |
| `huge=within_size` | 1.1259 s | 38.15 | 0.6695 | 20,493 | 542 | +542 / +542 |

两臂通过独立 SHA-256、5,120 个 CRC32C chunk、V3 终态、资源及清理检查。四条 lane 在两个样本的队列包数均接近 93 万，观察器未记录其他直连 TCP 或事件丢失。大页样本的发送端 TCP_INFO `rwnd_limited_us` 占四条 DATA 连接合计 busy time 的 17.1%，对照为 98.4%。墙钟节省 253 ms、接收 CPU 下降 24.0%、minor faults 减少 98.5%，表明本对样本的接收成本下降并伴随更少的接收窗口限制。样本未直接采集实际 PMD 或 folio 覆盖比例，四元组不同但实际队列与 IRQ 核匹配。大页样本的 542 次重传发生在四条 DATA 连接，按 q2–q5 分别为 125/152/196/69，与 R2 的设备 OOB/missed 增量同为 542。该关联支持优先检查 RX 队列，现有时间分辨率无法判定触发时刻或突发机制。对照同样被零重传门拒收。前向 35 Gbps 准入失败，双向 40 Gbps、8 GiB 稳态与断点恢复等待前置条件。

第一次 TLS 在内层隔离预检中观察到约 43.33 MB 的 R1 TX/R2 RX 增量，保留完整预检记录，实验 listener 和 payload 尚未创建。为继续独立双向验证，提交 `9017b88165e43ca7ebd08336cf3829059c8dfa5c` 登记专用 `-tls-resume` 运行 ID。只改实验登记，三个运行时二进制与前向相同。两端同提交同配置构建，三个 SHA-256 一致，39 项 runner 测试通过。复测通过两层隔离预检。负载为 5 GiB tmpfs、V3 四流、buffered inline mmap、256 KiB DATA、1 MiB SO_RCVBUF 请求、每流 1.5 GB/s pacing、CRC32C 1 MiB chunk、每 16 块 checkpoint、token 和控制及数据 TLS。

| 发送方向 | 5 GiB 三次诊断速率（Gbps） | 实验 socket 重传 | 通过网络和正确性门 | 达到 30 Gbps 且过门 |
| --- | --- | --- | --- | --- |
| R1 → R2 | 26.37 / 27.36 / 26.61 | 4 / 3 / 4 | 0/3 | 0/3 |
| R2 → R1 | 28.77 / 30.90 / 29.53 | 2 / 3 / 0 | 1/3 | 0/3 |

TLS 六次均通过控制及数据 TLS 验证、四 DATA 连接、独立 SHA、5,120 个 CRC32C chunk、资源与清理。双端 NIC 错误、OOB/missed 告警增量为零。五次拒收均由所属 DATA socket 的低量重传触发。R2 → R1 的 29.53 Gbps 通过逐 socket 网络门，样本期间 R1 主机全局 TCP 重传增加 1，未归属到本实验 socket。TLS 双向 30 Gbps 未通过。星光受管四流保留显式启用及回环验收结论，生产现场待验收。

### 收据与续验条件

R1 原始数据位于 `/home/Su/experiments/CPNetFlux`。前向 `2026-12-07-r770-cold-thp-admission-01-resume` 与 TLS `2026-12-07-r770-cold-thp-admission-01-tls-resume` 各有 `matching-builds.json`、`preflight.json`、`isolation.json`、逐样本 `r*-baseline.json` 和双方 `*.watch.jsonl`、`postflight.json`。TLS 初次预检目录为 `2026-12-07-r770-cold-thp-admission-01-tls`。各轮原始输出和 Beta 释放时间线位于 `2026-12-07-r770-cold-thp-continuation-02` 的 `window-*.log`、`*-launch-*.log`。两轮有负载的 postflight 均核验 payload、凭据、测试监听清理和生产身份一致。

复现从 R1 项目根按相同构建回执执行，以下为实际命令，历史收据应保留。

```bash
CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-resume \
  python3 -B tools/perf/run_r770_cold_thp.py run 9c252d6d657bc5aa6d457a328517d36c85c0f165
CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tls-resume \
  python3 -B tools/perf/run_r770_cold_thp.py run 9017b88165e43ca7ebd08336cf3829059c8dfa5c
```

下一步按[现有 RX 隔离方案](2026-12-07-r770-cold-thp-admission-01-result.md#复现及现场依赖)关联接收队列与短窗发送时序，区分大页组设备 OOB 和 TLS 的低量重传。当前轮已完成前向准入和普通 TLS 双向诊断，正式吞吐及其后续矩阵仍需独立准入。TLS 达标还需要前向相对三次诊断中位 26.61 Gbps 减少约 183 ms 的整任务时间，反向相对通过网络门的 29.53 Gbps 减少约 23 ms。
