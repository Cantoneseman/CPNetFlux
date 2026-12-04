# 星光数据管理 · CPNetFlux Web 组件（第一阶段）

第一阶段交付，临时联调 API v1。仅用于服务器之间的目录传输；不是星光官方前端/身份系统实现。外层侧栏只是嵌入布局示意，不能当作已复刻星光生产页面。

## 启动预览

在 R770-1 权威根目录执行：

```bash
python3 web/starlight/preview_server.py --port 8765
```

仅绑定 127.0.0.1。Windows 回环转发：

```powershell
ssh -N -o ExitOnForwardFailure=yes -L 127.0.0.1:18765:127.0.0.1:8765 r770-1
```

打开 http://127.0.0.1:18765/?mode=mock 。Chrome/Edge 现代浏览器，静态页面无需 Node、构建步骤、CDN 或 npm 运行依赖。

- 默认 URL 不带 mode=mock 时是真实模式；静态服务器未实现真实 API，会返回明确 503，绝不回退模拟器。
- 显式 mode=mock 才启用浏览器内模拟，持续显示“开发预览 · 模拟数据”；不读取平台文件，不传输数据。
- 场景用 scenario=default|failure|unknown|denied|no-locations|no-cancel。模拟任务存于当前 tab 的 sessionStorage，按场景隔离；刷新可查询，不与真实请求混用。
- 预览前缀可用 ?mode=real&api=/api/cpnetflux/v1 配置。后端接入后应由反向代理在同源下同时提供页面与 API。本静态服务器不会反代 API，也不保存任何身份密钥。

## 嵌入平台

复制此目录中的模块到平台静态资源路径，加载生产组件，不需要 preview.js/preview.css 或外层示意导航：

```html
<script type="module" src="/components/cpnetflux/cpnetflux-transfer.js"></script>
<cpnetflux-transfer api-base="/api/cpnetflux/v1"></cpnetflux-transfer>
```

组件使用 Shadow DOM 隔离样式，mode 默认为 real；测试时显式 mode="mock"。配置必须在挂载前提供；换身份或模式应移除旧组件并创建新实例，不能动态把一份数据池切换身份。宿主需设置容器宽度，字体继承组件基础规则。最小宽度按 390px 验证。

只读静态资源：cpnetflux-transfer.js、styles.js、api.js、mock.js（显式开发入口依赖）。生产可另行构建排除 mock，此轮不引入构建工具。

## API 唯一调用层

api.js 的 HttpApi 是唯一 HTTP 适配入口。contract.json 汇总临时 v1 字段；服务端含义以任务 HANDOFF v1 为准，尚不是广州官方契约。

| 操作 | 请求 |
|---|---|
| 授权位置 | GET {base}/options |
| 任务列表 | GET {base}/transfers |
| 创建 | POST {base}/transfers，Idempotency-Key UUID，body={source_id,source_path,destination_id,destination_path} |
| 详情 | GET {base}/transfers/{id} |
| 取消 | POST {base}/transfers/{id}/cancel |

默认 credentials=same-origin，无 localStorage token、站点密钥或浏览器自建身份。官方身份/CSRF/网关配置仍由后端与广州落实，不从 URL 接受跨域 API 或凭据。真实列表按 2 秒轮询；页面隐藏暂停轮询，移除组件清理 timer。关闭页面不发取消。

- 相对目录留空表示授权 root。UI 拒绝绝对路径、..、反斜线、控制字符等，但最终授权/符号链接/路径检查必须由服务端执行。
- queued/running 可按 capabilities.cancel 启用取消；先请求，再显示 cancelling，只有后端返回 cancelled 才标记取消完成。
- bytes_done/bytes_total=null 时显示“未知 / 未提供”，不显示 0% 或推算速度。百分比仅是后端两个字节数的展示比例，不是测量或完成判据；100% 不等于 succeeded/verification pass。
- verification=null 保持未知。校验算法和结果由响应提供，真实适配器不生成。
- 错误稳定 code/message 原样转义显示；403/401 刷新清除已有任务详情与列表，避免保留越权快照。
- 创建只有确认后才提交，忙时阻止重复点击。网络/超时或无效成功回执导致结果不明时，当前组件保留相同请求与 Idempotency-Key，用户“核对并继续”重放同一请求。不要在结果未核对时重载页面或换组件；此轮未持久化真实未确认草稿。
- resume/retry 没有约定，不提供假按钮；失败后核对原因并新建。速度、实时 phase、文件/range 不在 v1 快照内，未知或不展示。

## 验收

```bash
node --test web/starlight/tests/*.test.mjs
node --check web/starlight/cpnetflux-transfer.js
python3 -B -c "import ast,pathlib; ast.parse(pathlib.Path('web/starlight/preview_server.py').read_text())"
```

浏览器门禁在实际 Windows Chrome 上运行；外部安装的 Playwright 仅用于测试，不是组件依赖：

```powershell
$env:PREVIEW_URL='http://127.0.0.1:18765'
$env:PLAYWRIGHT_MODULE='C:\path\to\node_modules\playwright'
$env:CHROME_BIN='C:\Program Files\Google\Chrome\Application\chrome.exe'
$env:ARTIFACT_DIR='C:\path\outside\repo\starlight-evidence'
node browser-test.mjs
```

browser-test.mjs 从权威目录读取后仅复制到 Windows artifact 目录运行；不要在 Windows 副本开发。门禁使用明确模拟模式和拦截 HTTP fixture，覆盖真实 HttpApi 调用代码，**不证明真实 V3 任务或星光权限接通**。第二阶段后端需在 mode=real 下再验实际两节点目录传输、哈希与取消。

Native Qt、agent、V3 核心、站点配对与权限实现本轮未修改。没有本地文件上传、目录树浏览、单文件传输、自动恢复或自动重试。没有性能/跨机/RDMA 实验。
