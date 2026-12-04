# CPNetFlux 密钥更换和撤销后重配

输入提交 `312a89a7c14455dd53f88690755c7d36efd27e59`。目标是让两站在维护窗口内依照管理员对两套新公钥的独立核验，重建信任并重新批准目录。

- `rotate-keys --agent` 为本站生成新 agent 密钥，可同时使用 `--v3-certificate` 和 `--v3-key` 装载验证过的 V3 密钥对。也支持独立 V3 更换。保留站点 ID、节点 ID、端点及递增版本。本地既有对端再次确认并重新授权。撤销记录继续有效。
- 对端管理员先撤销既有记录，再用 `repair-peer SITE_ID CARD --fingerprint ... --v3-fingerprint ...` 核对签名、两套公钥指纹、站点及节点 ID、严格递增版本和唯一性。操作结果为待确认。重新完成双向 TLS、重新授予目录权限，再加载 V3 信任配置。
- 适用范围为已部署 V3 TCP 双站点。计划内操作要求停止受影响的 V3 服务并协调两端。协议、系统网络、在线密钥轮换、历史任务迁移与性能验收不在本轮范围。整个主机或本站管理员账号失陷时由运维先恢复可信主机，重新部署后再建立信任。

## 执行和验收

先修改 `tools/test/run_cpnetflux_site_agent_test.py`，以真实 TLS 和 V3 校验更换、拒绝和授权路径。然后修改 `tools/site/cpnetflux_site.py`，保证更换材料先验证，新的 agent 私钥先独立写入，最后原子持久化引用。源码包入口增加在 `README.md`。发布手册位于 `docs/release/SITE_PAIRING_RUNBOOK.md`。

验收覆盖普通导入拒绝密钥变更、未撤销拒绝重配、错误指纹和旧版本拒绝、拒绝无授权传输、维护窗口切换后真实 V3 传输。两端运行定向 CTest 并核对固定提交、agent 和三份运行时程序 SHA-256。双端功能复验使用独立临时目录、小文件和网络计数，保留日志与清理证据。最后推送结果并从固定提交导出完整源码包，取回 Windows 校验。

## 验收结果

代码提交 `bdaa2349bd1e3ab48e79dbbeb93004f8fd5dc643` 已推送及回读。新增用例在旧 CLI 上因两个子命令尚未实现而失败。实现后 agent 测试通过 5/5。两端在同一代码提交、既有 RelWithDebInfo 配置下构建，定向 CTest 各通过 7/7。

~~~sh
cmake --build build --target cpnetflux-gridftp-server cpnetflux-tree-download-client cpnetflux-tree-upload-client -j 4
ctest --test-dir build -R 'cpnetflux_site|cpnetflux_gridftp_control_mtls_smoke|cpnetflux_gridftp_data_tls_smoke|cpnetflux_gridftp_control_metadata_smoke' --output-on-failure
sha256sum tools/site/cpnetflux_site.py build/cpnetflux-gridftp-server build/cpnetflux-tree-upload-client build/cpnetflux-tree-download-client
~~~

| 文件 | 双端 SHA-256 |
| --- | --- |
| cpnetflux_site.py | `68cfaeca689af8236c1ab74524e6accafb214775158978114c4d19d88e1d7cf6` |
| cpnetflux-gridftp-server | `e1475a457142c4f4f34854747de29034696f3ffd31cc44b478b405f67486fbca` |
| cpnetflux-tree-upload-client | `8777540d704a365b63da77fc70fbaca163e2ac98aa9ec561e9f7251b49993176` |
| cpnetflux-tree-download-client | `66614655ca2f8442759d9d304c0c731e72e8b85f458ba668ea524ed0e315085f` |

R770 双机先以 v1 名片配对并授权，再相互撤销、分别轮换两套密钥、交换 v2 名片。普通导入无法撤销禁用，重配拒绝旧版本及错误指纹。双向 TLS 确认保留站点与节点 ID。两端用旧 V3 私钥启动传输均被拒绝。用新身份连接时，重新授权前目录请求均被拒绝，数据连接数和已传字节均为 0。重新授权产生新修订号，四次 1 MiB 上传和下载成功。两端分别显式绑定 192.168.100.1 和 192.168.100.2，路由经 eno17095np0，往返独立 SHA-256 分别为 `d9551910845d7c807333469307ac02375161c7eaa8f1e4d5c5b72457d1873dd5` 及 `0460b22a3b16c2c889f68b3a52eaa877ac78eab4d5350afb849d5d3528069483`。

功能门通过。接口 RX/TX errors、dropped、missed 和 OOB 均为零增量。整机 TCP 重传两端分别 +24 和 +0，零重传门未通过，主机级计数无法定位到单条连接。两端实验进程、临时凭据和临时目录已清理，生产 2121 监听核验通过。

R770-1 的 `/home/Su/experiments/CPNetFlux/2026-12-04-site-pairing-repair` 保留验收驱动器、授权拒绝日志、路由、网络快照及 `result.json`。深圳与广州按部署手册第 6 节演练双方管理员的独立核验、服务切换和重新授权。现场系统服务和网络策略待部署验证。
