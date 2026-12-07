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

后续从[双机复现命令](2026-12-07-r770-cold-thp-continuation-02-result.md#继续验收) 继续。独立窗口先执行 `-resume` 与 `-tls`，两阶段均保留完整原始收据。前向准入通过才执行同版本 `-ab`、`-long` 和单独的 8 GiB 恢复。星光现场晋级需观察双向真实站点四流、长期资源和应用速率。
