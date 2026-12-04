# 星光数据管理 CPNetFlux 后端联调结果

2026-12-04，R770 功能联调通过。输入提交 `42fd5688ca9110cb90d78291b32a55dd7567413e`。验收运行时固定为 `285ee98062b40b0705a33c5e25536ff902094e6f`，已推送并通过 GitHub 回读确认。R770-1 和 R770-2 在该提交上以相同构建配置验收。后续结果提交仅补此记录。

## 实现

- `tools/starlight/cpnetflux_starlight.py` 提供同源 v1 API。受信 Unix socket 和固定身份回环是两种独立启动模式。任务按租户和用户隔离。SQLite 原子完成提交、幂等匹配、排队抢占和取消。队列有界，同实例串行执行。
- `tools/site/cpnetflux_site.py` 转发 `--json-summary` 并沿用站点授权、绑定、双向证书和受管 V3 TCP。适配器同时核对受控子进程退出和摘要的方向、目录、TLS、文件/目录计数和 CRC32C 证据。运行中字节返回 `null`。
- 进程异常退出时，继承的状态锁防止并行重启。重新启动后，未确认的在途任务隔离，原幂等键仍返回原任务。排队任务在执行前重新检查授权。取消限排队状态。
- Web 组件按 `allows_relative_path` 锁定远端路径，按 `can_cancel` 控制按钮。Linux 安装纳入站点脚本、适配器、前端和配置/服务示例。部署细节见同仓库 STARLIGHT_RUNBOOK.md。

## 门禁与构建

```bash
cmake -S . -B build
cmake --build build --target cpnetflux-gridftp-server cpnetflux-tree-upload-client cpnetflux-tree-download-client -j 4
ctest --test-dir build --output-on-failure -R 'cpnetflux_starlight|cpnetflux_site|cpnetflux_gridftp_control_mtls_smoke|cpnetflux_gridftp_data_tls_smoke|cpnetflux_gridftp_control_metadata_smoke'
node --test web/starlight/tests/*.test.mjs
node --check web/starlight/cpnetflux-transfer.js
node --check web/starlight/tests/browser-live-test.mjs
cmake --install build --prefix /home/Su/experiments/CPNetFlux/2026-12-04-starlight-integration/backend/install-stage
cpack --config build/CPackConfig.cmake -G TGZ -B /home/Su/experiments/CPNetFlux/2026-12-04-starlight-integration/backend/packages
```

- CTest 8/8。适配器门禁包含 5 组真实 HTTP 测试，覆盖 Unix socket 无身份/跨用户、路径越界和符号链接、原子幂等与冲突、排队取消、拒绝运行中取消、退出 0 缺少摘要、跨源请求，以及中断后防止重复执行。排队和进程异常覆盖由本机受控工作进程稳定复现。
- 前端 17/17 Node 测试及 12 组已安装 Chrome 的模拟/HTTP 夹具回归通过。真实联调用同一 Chrome 的 1440×900 窗口，无页面脚本错误。
- 阶段安装通过，已安装站点 CLI 和适配器可启动帮助入口。TGZ 归档内容核对通过，含两套服务样例、联调配置和静态页。包位于下方证据根的 `packages/cpnetflux-0.1.0+git.285ee98062b4-x86_64.tar.gz`，SHA-256 为 `f545d50b094f0669277df01ab0bbc26b8dcd1db5b8c0f4443a6ab184f414fdaf`。
- 两端均为 Ninja、RelWithDebInfo，TLS、RDMA、ISA-L、io_uring 启用，桌面关闭。实际互传选择 TCP。三份二进制的两端 SHA-256 一致。

| 二进制 | SHA-256 |
| --- | --- |
| cpnetflux-gridftp-server | `e1475a457142c4f4f34854747de29034696f3ffd31cc44b478b405f67486fbca` |
| cpnetflux-tree-upload-client | `8777540d704a365b63da77fc70fbaca163e2ac98aa9ec561e9f7251b49993176` |
| cpnetflux-tree-download-client | `66614655ca2f8442759d9d304c0c731e72e8b85f458ba668ea524ed0e315085f` |

## 浏览器双机结果

证据根为 R770-1 的 `/home/Su/experiments/CPNetFlux/2026-12-04-starlight-integration/backend`。最终复核在 `confirmed/`。在 R770-1 以该目录的 `python3 -B live_acceptance.py prepare` 启动隔离站点，用 Windows 回环 SSH 转发和 `node browser-live-test.mjs` 创建任务，回传 Chrome 收据后在 R770-1 用 `python3 -B live_acceptance.py verify` 核验和清理。复用工具需要新的隔离证据目录。完整地址、构建配置和路由见收据。两端显式使用 192.168.100.1/2，路由为 eno17095np0。

| 方向 | 浏览器任务 | 逻辑字节 | V3 目录摘要 | 独立核验 |
| --- | --- | ---: | --- | --- |
| R770-1 → R770-2 上传 | `8508aabec6444c5a815d496fdf67f6c3` | 1,048,616 | `crc32c:d48887a4` | 两端逐文件 SHA-256 一致 |
| R770-2 → R770-1 下载 | `3123f62ef8994f72b8848277c44ef9f2` | 1,048,618 | `crc32c:f541f987` | 两端逐文件 SHA-256 一致 |

每项均完成两个文件、两个目录，包含嵌套空目录。摘要确认控制面和数据面 TLS。网页验了真实路径拒绝、远端目录锁定、同键重放、冲突返回、终态和刷新后任务查询。SHA-256、浏览器收据、截图、JSON 摘要、端侧日志、路由及清理记录分别见 `confirmed/live-result.json`、`confirmed/browser-live-results.json`、`confirmed/state/runs/` 和 `confirmed/cleanup.json`。

两端网卡错误、丢包、missed、OOB 增量均为零。主机级 TCP 重传计数 R770-1 增加 17，R770-2 增加 0，缺少逐连接归因。只以该运行验收功能和完整性。首轮数据核验也通过，主机计数增加 14/3。测试脚本退出时曾误判归档服务已经重启，后续重复执行取证覆盖了首轮聚合收据。已修正 PID 检查和防重复覆盖逻辑，在独立 `confirmed/` 目录完整复核。

两端测试目录和本轮站点/V3 listener 均清理并核对 2121。保留了回环的真实任务归档预览，当前 Windows 访问 `http://127.0.0.1:18766/?mode=real` 可查看已完成任务。归档实例已撤下测试位置。模拟入口仍可通过 18765 查看。

## 现场交接

广州需确认官方入口及同源网关、身份字段和 CSRF 校验、挂载协议与 UID/GID、项目目录授权、只读源的 checkpoint 位置、目标覆盖和配额。持久化暂按单实例 SQLite 联调。运行中取消、实时进度和自动恢复留待后续验证。提交并回读结果后，本阶段归还 R770-1 写入权。
