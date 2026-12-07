# 星光数据管理 · CPNetFlux 联调部署

联调适配器运行在可访问平台目录、并已和远端配对的 Linux 数据节点上。浏览器同源调用临时 v1。控制连接和文件数据由节点间受管 V3 TCP 传输，控制和数据连接都要求 TLS。广州需提供平台入口、可信身份映射和挂载权限后才能部署正式接入。

## 安装和站点准备

安装启用 TLS 的 CPNetFlux Linux 构建，系统需 Python 3.10+（含 sqlite3）、OpenSSL 与构建的动态库。CMake 安装提供 bin 下的 V3 工具、libexec/cpnetflux 下的站点和适配脚本、share/cpnetflux/starlight 下的静态页面，以及 share/cpnetflux/deployment 下的配置与 systemd 示例。默认示例使用 /usr 前缀。自定义前缀或 libexec 路径时，按安装清单调整配置和 unit 的 ExecStart。站点 agent 与 V3 示例沿用 /opt 布局，使用安装包时调整它们的程序路径与 bin-dir。

按 SITE_PAIRING_RUNBOOK.md 初始化、交换指纹、确认端点并建立远端授权。站点配置、私钥、服务配置与 SQLite 应由专用服务用户持有或受管理员保护。适配器需以站点配置所属用户运行。按项目分配本地根目录和远端别名，分别授权为读来源或写目标。不要将受不同身份控制的目录配置为相互重叠的授权。使用服务受控的挂载和命名空间，禁止非受信使用者在传输期间替换目录、挂载或链入外部文件。普通路径检查无法代替操作系统的文件访问隔离。

源目录须存在。下载的本地目标允许新建最后一级，父目录须已存在。原生 V3 在指定本地目录旁写 manifest，预先为对应服务账号安排路径、空间和权限。源快照、目标覆盖策略、存储配额与挂载 UID/GID 映射由现场管理员和平台确认。远端路径只接受配置中的完整授权别名。

## 四流联调

站点 V3 服务和星光适配器默认使用单流。联调时管理员可给对端的 `start-v3` 加 `--site-lanes 4`，再设星光部署配置的 `"site_lanes": 4`。站点 CLI 直接联调也可在 `transfer` 上加 `--site-lanes 4`。每条控制和数据连接都执行站点 mTLS 校验，并使用各自控制连接的 DATA proof。每条 lane 使用同一任务的方向、授权别名和批次。若对端未启用该配置，四流任务会退出。排队任务保存其工作计划，修改流数后旧任务按配置变化提示失败。

四流已通过本机功能与单条 DATA 连接中断恢复验证。在现场性能及互操作验收完成前，星光部署示例使用单流。

## 受信网关

1. 根据 starlight.example.json 生成受管理员管理的配置，填入真实站点、目录、租户/用户和唯一 HTTPS public_origin。创建服务用户、网关专用组 cpnetflux-starlight 和所需目录。确保只有平台网关与适配器能访问该组。进程状态目录必须归适配器用户且权限 0700。
2. 用样例 unit 启动 `systemctl start cpnetflux-starlight`，通过 `systemctl status` 和 `journalctl -u cpnetflux-starlight` 查看状态，停用执行 `systemctl stop cpnetflux-starlight`。示例安装不会自动启动。
3. 网关完成平台认证、会话和 CSRF 检查，剥离调用方传来的 X-CPNetFlux-Tenant 和 X-CPNetFlux-User，再注入平台认证过的稳定租户和用户，转发至 /run/cpnetflux-starlight/api.sock。任何可连接 socket 的进程都是受信调用者。给代理配置路径、请求速率与体积限制，且勿缓存 API。浏览器只持有平台会话。可在平台同源挂载 web/starlight/README.md 中的组件。

## R770 回环联调

参考同目录的 starlight.example.json，将源路径、对端别名、web_dir 和状态路径替换成联调目录，再额外添加 `"loopback_principal": ["example-center", "example-user"]`，其值必须匹配 principals 中一项。仅把隔离测试数据授权给该身份。回环模式调用者共享这一个身份，任何能访问端口的本机进程都可以使用它。

```bash
python3 tools/starlight/cpnetflux_starlight.py --config /path/to/test.json --loopback-port 8766
```

```powershell
ssh -N -o ExitOnForwardFailure=yes -L 127.0.0.1:18766:127.0.0.1:8766 r770-1
```

Windows 打开 http://127.0.0.1:18766/?mode=real。退出前台运行的适配器用 Ctrl+C。完整浏览器双机验收先固定两端代码和二进制，再运行 web/starlight/tests/browser-live-test.mjs。

## 任务状态与恢复

提交用租户、用户、Idempotency-Key 做幂等。列表返回最近 100 项，旧任务仍可按 ID 查询。每实例有一个串行 V3 工作进程和最多 128 个待执行任务。只有排队可取消。运行中返回未知字节数，任务成功需要正常退出及可核对的 V3 成功摘要，文件/目录全部完成和 CRC32C 证据齐备。Web 状态不代表额外的端到端 SHA-256 检查。

状态与日志存于 state_dir 下 transfers.sqlite3 和 runs/{id}。启动时同一个状态库只允许一个活动适配器或其子进程。若适配器被意外中断，继承的锁防止另一个实例在旧进程仍执行时重启。同一提交可查询原任务，正在执行的任务在下一次启动时标记为 restart_uncertain，排队任务重新检查授权后才能启动。中断或超时会阻止向同一目标、或与其重叠的本地目录继续提交，管理员应核对两端进程、目录和摘要，再按站点运维流程安排恢复。v1 没有运行中取消、适配器重启后自动恢复或人工解除隔离 API。保留证据目录、数据库及其 WAL，按部署方的备份和保留策略运维。

广州对接需确认网关的身份字段与可信调用方式、挂载与 UID/GID、授权的项目目录、只读源及 checkpoint 安排、目标覆盖、配额和中断后操作责任。
