# CPNetFlux 站点证书和 agent 地址续期

输入提交 `3b0425f0138a13c0a79f9dbce9a06de08053e16e`。首版双站互认、授权和 V3 传输通过 R770 功能验收。当前配置允许修改 agent 端口和 V3 地址，但两个证书和 agent IPv4 无法在保留站点身份的情况下更新。

## 范围与非目标

- 扩展 `renew-card`，支持用原 agent 密钥重签证书，支持修改 agent IPv4，支持提供同 V3 公钥且满足现有 TLS 名称和双向用途的新证书。
- 保持 site_id、node_id 和两套 SPKI 指纹。现有名片格式、版本防回退与目录授权规则继续生效。收到新版名片后重新确认，对应有效授权和修订号沿用，过期授权仍需本地续签。
- 密钥更换、泄露重配、公网回退、多 DTN、运行中无停机切换、性能和系统网络配置留给独立阶段。

## 实现与验收

1. 在 `tools/test/run_cpnetflux_site_agent_test.py` 中增加真实 TLS/受管 V3 回归。原状态已建立，检查 agent 地址和证书变更、V3 同公钥续期、错误 V3 公钥拒绝及状态保留。先确认新增回归能识别旧行为。
2. 修改 `tools/site/cpnetflux_site.py`。本地 TLS 由同一状态快照读取当前证书。续期只在全部验证成功后保存状态。使用原有导入和确认入口完成切换。
3. 在 `docs/release/SITE_PAIRING_RUNBOOK.md` 补正常更新流程、回退采用更高版本的规则和现场验收边界。定向运行站点卡片、agent、证书固定、数据绑定、控制 mTLS、数据 TLS 和控制元数据 CTest。
4. R770-1 验收后提交并推送。R770-2 只检出固定版本，在相同 CMake 配置下构建并核对三份运行时程序 SHA-256。更新本文结果和现场交接。

## 2026-12-04 验收结果

代码提交 `86bc0f550c90ffe335f7873fbc1110b15a02fa32`，已推送并从 GitHub 同分支回读。两端使用既有 RelWithDebInfo、TLS、RDMA、ISA-L 和 io_uring 构建配置，在该提交运行以下命令。

~~~sh
cmake --build build --target cpnetflux-gridftp-server cpnetflux-tree-download-client cpnetflux-tree-upload-client -j 4
ctest --test-dir build -R 'cpnetflux_site|cpnetflux_gridftp_control_mtls_smoke|cpnetflux_gridftp_data_tls_smoke|cpnetflux_gridftp_control_metadata_smoke' --output-on-failure
sha256sum tools/site/cpnetflux_site.py build/cpnetflux-gridftp-server build/cpnetflux-tree-upload-client build/cpnetflux-tree-download-client
~~~

新增回归在旧 CLI 上有两项因参数未实现失败，修改后 agent 测试 4/4，两端定向 CTest 各 7/7。回环测试覆盖 agent IPv4 迁移、拒绝其他 V3 公钥、沿用原授权以及更新后真实 V3 上传下载。双端文件摘要一致。

| 文件 | SHA-256 |
| --- | --- |
| cpnetflux_site.py | `7c10a40f785cc773c02172ed7ac035148b0b822fdb08a11a6721578b3864f5dc` |
| cpnetflux-gridftp-server | `e1475a457142c4f4f34854747de29034696f3ffd31cc44b478b405f67486fbca` |
| cpnetflux-tree-upload-client | `8777540d704a365b63da77fc70fbaca163e2ac98aa9ec561e9f7251b49993176` |
| cpnetflux-tree-download-client | `66614655ca2f8442759d9d304c0c731e72e8b85f458ba668ea524ed0e315085f` |

双机使用 192.168.100.1 与 192.168.100.2，V3 显式绑定，路由均经 eno17095np0。两站分别从 v1 配对，批准上传和下载后重签 agent 及 V3 证书并交换 v2 名片。R2 同时迁移 agent 端口 55470 → 55472。旧名片拒绝，新名片待确认。重确认后站点 ID、公钥指纹与目录授权修订号一致，四个 1 MiB 任务成功并通过独立 SHA-256。R1 和 R2 各自发起的往返摘要分别是 `d9551910845d7c807333469307ac02375161c7eaa8f1e4d5c5b72457d1873dd5` 和 `0460b22a3b16c2c889f68b3a52eaa877ac78eab4d5350afb849d5d3528069483`。

首轮驱动器误将两端不同源文件的摘要交叉比较，退出 1，两端临时状态已清理。原证据保留在 R770-1 的 `/home/Su/experiments/CPNetFlux/2026-12-04-site-pairing-renewal`。修正后复跑结果位于 `/home/Su/experiments/CPNetFlux/2026-12-04-site-pairing-renewal-rerun`，包含驱动器、路由、任务日志、摘要和前后网络快照。定向 NIC errors、missed、OOB、dropped 均为零增量。整机 `TcpRetransSegs` 在两端分别增加 20 和 1，采样窗口覆盖完整配对流程，归因到特定连接需要单流观测。功能验证通过，双机零重传门未通过。试验进程、临时证书和 /dev/shm 临时目录均已清理，生产 2121 仍在监听。

现场交接按部署手册演练首次配对、换证和维护窗口内的服务重启。深圳与广州的实际网络、systemd 运行和证书及防火墙策略待现场验证。后续身份生命周期范围包括密钥更换和撤销后安全重配。
