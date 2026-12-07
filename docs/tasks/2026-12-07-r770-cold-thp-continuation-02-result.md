# R770 大页与四流 TLS 续验结果

2026-12-07，输入 `19d5f6c22505ac1b8a06470d01c7be1c5ec93735`。准入脚本提交 `0dc4230955edec55ae0750da30bdbccf440be6f1` 新增独立 `-resume` 收据目录，保留两次隔离失败。采样期间复用 socket 快照和 TCP 销毁事件记录直连的额外 TCP 四元组，出现即拒收样本。星光授权设计与本机回归在 `5a04cde5da0cb8f1cc4a323e6fa46344474158c5`。两个提交均已推送回读。

## 直连窗口

- 原 Beta 校准 PID `715458` 确认退出，`calibration-initial.exit` 为 `0`，归档初始日志有 768 条校准记录。BACS 在 TCP `32200/32201` 继续使用相同直连。18:10:00 至 18:10:07 的四次配对观测中，R1 TX 增加 268,262,774 B，R2 RX 增加 264,428,236 B。两端轮询时点略有偏移，部分瞬时检查的 socket 列表为空。
- BACS 的 validation 和 stress 进程结束后，18:13:31 发载前检查又在 `41621/41800–41803` 看到另一轮 Beta 校准的连接。该轮独立 PID `836229`，18:17:09 仍在运行，实际日志 `calibration-repaired.log` 有 88 条校准记录。单次空表不足以认定链路已释放。
- 双机前向 35 Gbps 和四流 TLS 30 Gbps 都停在发载前窗口检查。双向 40 Gbps、8 GiB 稳态与中断恢复仍待验证。本轮没有新的跨机吞吐样本。双端检查 `-resume`、`-tls` 的实验与 payload 路径均未创建，生产 2121 为原 PID 2591/7437。双端直连路由和 1024/1024 ring 与原配置一致。
- 预检证据在 R1 `/home/Su/experiments/CPNetFlux/2026-12-07-r770-cold-thp-continuation-02` 的 `idle-before-admission-v2.log`、`idle-resume.log` 和 `final-window-state.log`。第一版空载记录命令误从 R1 解析自身 SSH 别名，改为在本机采样 R1，管理 SSH 采样 R2。以修正后的记录为准。

## 构建与本机验收

R1 与 R2 均在固定提交 `5a04cde5da0cb8f1cc4a323e6fa46344474158c5` 用现有 `build` 配置构建以下三目标。CMake/Ninja 回执均为 no work to do。三项 SHA-256 双端一致。

| 二进制 | SHA-256 |
| --- | --- |
| `cpnetflux-gridftp-server` | `f862766de5a1132a9f5ce0e14c6e16d9e6ee725bd850478a45333da6235fb334` |
| `cpnetflux-tree-download-client` | `ae8d3344882b22c56b513cb3f3a4c1779202288c9eb1605884cac72c1ed45e94` |
| `cpnetflux-tree-upload-client` | `21c4b71f9713aa3d4ed9426791b2e068e7fbf38783cb447ab5649c440a8764b0` |

- Python runner 门禁 39/39。新增用例验证局部观察器记录采样及连接销毁事件里的额外直连 TCP，同时跳过管理网和 TIME_WAIT。真实 loopback sock_diag 自检捕获两端关闭事件，接收 1 B，零重传、零事件丢失。
- `cpnetflux_site_binding` 连续通过三次。新增两个各自单流的并发受管下载，检查授权别名、实际文件字节、每个任务独立 JSON 摘要以及控制和 DATA mTLS。星光适配器、站点 pin、站点卡、agent workflow、通用 mTLS 和 lane 恢复均通过。受管四流的实现与实测仍待通用路径验收。[批次授权和连接所有权设计](2026-12-07-r770-starlight-managed-multilane-design.md)
- 本机 mmap 配置、写入故障、成本基准、映射生命周期、四流大帧 TLS 和接收缓冲中断恢复六项 CTest 均通过。历史 R2 私有 tmpfs 5 GiB 三对冷写的准备加写入墙钟中位节省 370.3 ms，可作为候选依据。现阶段继续以跨机同负载准入结果判断端到端收益。[历史本机原始口径](2026-12-07-r770-cold-thp-admission-01-result.md)

```bash
cmake --build build --parallel 4 --target cpnetflux-gridftp-server cpnetflux-tree-download-client cpnetflux-tree-upload-client
sha256sum build/cpnetflux-{gridftp-server,tree-download-client,tree-upload-client}
python3 -B tools/perf/test_r770_annual_optimized_runner.py
bash -n tools/perf/run_r770_cold_thp_receiver.sh
ctest --test-dir build --output-on-failure --repeat until-fail:3 -R '^cpnetflux_site_binding$'
ctest --test-dir build --output-on-failure -R '^cpnetflux_(site_v3_pin|site_cards|site_agent_workflow|starlight_adapter|gridftp_control_mtls_smoke|lane_recovery_smoke)$'
ctest --test-dir build --output-on-failure -R '^cpnetflux_(tls_large_data_comfort|mapped_(cost_bench|lifecycle|download_config|download_fault)|large_data_receive_buffer_resume)_smoke$'
```

## 继续验收

等交叉任务自然释放两端。连续核对直连接口双向字节、空闲 socket、构建进程和生产 PID，再在 R1 依次运行 `-resume` 与独立 `-tls`。每阶段以 `postflight.json` 的 `stage_pass`、逐样本验收和清理结果为准。只有相同运行时提交下，前向两臂干净、`within_size` 快于 `never` 且达到 35 Gbps，才启动 `-ab`。双向各五对达到 40 Gbps 后再做 `-long` 及对应 8 GiB 中断恢复，后者需独立收据。全部阶段使用同一固定提交。

```bash
fixed=$(git rev-parse HEAD)
# Confirm the same build receipt on R1 and R2 before each run.
CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-resume \
  python3 -B tools/perf/run_r770_cold_thp.py run "$fixed"
CPNETFLUX_COLD_THP_RUN=2026-12-07-r770-cold-thp-admission-01-tls \
  python3 -B tools/perf/run_r770_cold_thp.py run "$fixed"
```
